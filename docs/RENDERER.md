# Renderer

Câmeras, materiais, o render graph de cada frame, sombras, efeitos de imagem e ray tracing. Os shaders do jogo estão em [SHADERS.md](SHADERS.md), e o desenho do mundo circular em [WORLD_SPACE.md](WORLD_SPACE.md#renderização-na-emenda-nova_wrap_render_modes).

- [Câmeras](#câmeras) · [Materiais](#materiais)
- [Render graph](#render-graph) · [Culling na GPU](#culling-na-gpu)
- [Sombras](#sombras) · [Anti-aliasing](#anti-aliasing) · [Bloom](#bloom) · [SSAO](#ssao) · [Exposição automática](#exposição-automática)
- [Ray tracing](#ray-tracing)
- [Medir e capturar](#medir-e-capturar)

## Câmeras

Uma entidade com `CameraComponent` (`primary`) é a câmera do jogo. `projection` escolhe entre `Perspective` (`fovY`) e `Orthographic` (`orthoSize`: a altura da vista em metros; a largura segue a proporção da tela), com `nearClip` e `farClip` nos dois casos. Sem ECS, use `CameraData::relative` / `relativeLookAt`, ou `relativeOrthographic` / `relativeOrthographicLookAt`.

Tudo no renderer funciona nas duas projeções:
- culling, oclusão, sombras em cascata (as fatias de uma vista ortográfica têm largura constante), TAA e vetores de movimento;
- a reconstrução de posição pela profundidade no SSAO e no pós (`nova_viewPositionAt` em `nova/common.glsl`; `nova_viewPosition` no pós);
- a direção de visão dos materiais (`Surface::viewDir`, por `nova_toViewer`): no ortográfico ela é a mesma em todos os pixels, e o especular e os reflexos usam essa direção;
- os raios das visualizações traçadas e do path tracer, que saem do plano near de cada pixel.

No editor, `Orthographic viewport` (painel Renderer) deixa a vista do viewport ortográfica, e a roda do mouse dá zoom, enquanto o botão direito está pressionado. O desenho da câmera na cena vira uma caixa. `Sandbox --ortho [altura]` usa uma câmera ortográfica.

## Materiais

O `Material` segue o modelo PBR do glTF:
- cor base (`baseColor` × `baseColorTexture`, sRGB), metálico e rugosidade (× `metallicRoughnessTexture`: G rugosidade, B metálico);
- `normalTexture` (mapa de normal em espaço tangente, convenção glTF; `normalScale`), aplicado sem tangentes guardadas, pelas derivadas de posição e UV na tela;
- `occlusionTexture` (R; `occlusionStrength`), que escurece a luz ambiente; `emissiveTexture` (sRGB) × `emissive` × `emissiveStrength`;
- `alphaMode`: `Opaque`, `Mask` (recorte abaixo de `alphaCutoff`: folhagem, cercas) ou `Blend` (transparente: desenhado depois dos opacos, de trás para frente, sem escrever profundidade e sem projetar sombra por ray tracing);
- `doubleSided`: as duas faces (sem descarte de faces de trás);
- `uvScale`, `uvRotation`, `uvOffset`: transformação de UV de todas as texturas (como a `KHR_texture_transform` do glTF, lida da textura de cor); escala 4 repete a textura 4 vezes.

### Texturas e mipmaps

O glTF traz tudo isso, criando cada textura no espaço de cor certo (cor e emissiva em sRGB, os mapas de dados lineares; `Renderer::createTexture2D(..., srgb)`). Toda textura ganha a **cadeia completa de mipmaps**, gerada no upload (`Device::uploadTexture`, por blits lineares), e é amostrada com filtragem trilinear e anisotrópica (16×): de longe ou de lado, ela fica filtrada em vez de cintilar. Formatos que não aceitam blit linear ficam com um nível. Num recorte (`Mask`), a média do alfa nos níveis menores pode afinar o recorte à distância.

Materiais de jogo (`nova/material.glsl`) recebem `Surface::alpha` e `Surface::occlusion` também. O cenário **Surfaces** do sandbox mostra cada recurso.

As sombras por ray tracing respeitam o recorte: os raios testam o alfa da textura no ponto atingido (instâncias recortadas são não opacas no TLAS), então uma grade projeta sombra com os furos.

## Render graph

Cada frame é um `RenderGraph` (`nova/renderer/RenderGraph.h`). Os passes declaram as texturas que leem e escrevem, e são executados na ordem em que foram adicionados:

`[skinned shapes] → [TLAS build] → [shadow maps] → Forward (céu, opacos, transparentes; HDR + parte ambiente + movimento) → [SSAO] → [visualização traçada ou path tracer] → passes BeforeTaa → [TAA] → passes AfterOpaque → pós-processos (HDR) → passes BeforeTonemap → [bloom] → [exposição automática] → Tonemap → [FXAA] (saída) → passes AfterTonemap → [debug lines]`

Com base no que cada passe declara, o graph:
- **descarta os passes de que nada precisa:** fica só o que alimenta uma saída (uma textura importada com estado final, ou marcada com `markOutput`) ou tem efeito colateral (`sideEffect()`: buffers, estruturas de aceleração);
- **faz as transições:** attachments, `sample` (ShaderRead), `storage` (UnorderedAccess) e o estado final das importadas;
- **cria as texturas transitórias** (`create`) a partir de um pool mantido entre frames. Transitórias do mesmo tamanho e formato cujos tempos de vida não se sobrepõem dividem a mesma textura. Por isso uma cadeia de pós-processos usa só duas, e o atlas de sombras não existe quando não é usado.

O jogo adiciona passes em quatro pontos: `RenderStage::BeforeTaa` (depois do forward, do SSAO e das visualizações traçadas, antes do TAA), `AfterOpaque`, `BeforeTonemap` e `AfterTonemap`. O TAA média o que é desenhado em `BeforeTaa`, então ali um passe com ruído pode girar o padrão a cada frame; nos outros três estágios, use um padrão fixo.

```cpp
#include <nova/renderer/GpuTypes.h> // gpu::PostProcessPush

auto blur = renderer().shaders().load("assets/shaders/blur.frag"); // nova/postprocess.glsl
renderer().addRenderPasses(RenderStage::BeforeTonemap, [&, blur](RenderGraphFrame& f) {
    rhi::PipelineHandle p = renderer().postProcessPipeline(blur);
    if (!p) return;
    const RGTexture src = f.color, depth = f.depth;
    const RGTexture out = f.graph.create({f.extent.width, f.extent.height, Renderer::kHdrFormat, "blur"});
    const u64 frame = f.frameData;
    f.graph.addPass("Blur").sample(src).sample(depth).color(out, rhi::LoadOp::DontCare).execute([=](RenderPassContext& ctx) {
        ctx.cmd.bindPipeline(p);
        gpu::PostProcessPush push{frame, ctx.bindlessIndex(src)}; // o push de nova/postprocess.glsl
        push.depthTexture = ctx.bindlessIndex(depth);             // nova_depth (sampled: declared above)
        ctx.cmd.pushConstants(push);
        ctx.cmd.draw(3);
    });
    f.color = out; // os passes seguintes e o tonemap leem o resultado
});
```

## Culling na GPU

`RenderSettings::gpuCulling`, ligado por padrão. Os draws opacos comuns (sem esqueleto e sem corte por triângulo na emenda) não são mais desenhados um a um:
- um compute shader (`cull.comp`, o passe "GPU culling") testa a esfera envolvente de cada instância contra o frustum;
- as visíveis são agrupadas por pipeline e malha, e cada grupo vira um `drawIndexedIndirect` só, com uma lista das instâncias visíveis lida pelo vertex shader (`gl_InstanceIndex`). Cem caixas iguais são um draw;
- os transparentes (ordenados por distância), as malhas com esqueleto e as cópias cortadas por triângulo continuam no caminho de um draw por instância;
- materiais de jogo não mudam: `nova_instance()` lê a instância que o vertex shader passa (`vInstance`);
- precisa de `DeviceCaps::drawIndirectFirstInstance`; sem isso, tudo é desenhado sem culling;
- o que a GPU escreve (comandos, listas de visíveis, estados, contadores) fica num buffer na memória dela, e os comandos iniciais são copiados do buffer de upload;
- as sombras não mudam: a TLAS e os shadow maps têm todos os objetos;
- `RenderStats` traz os grupos e quantas instâncias a GPU testou e achou visíveis (lido de volta alguns frames depois, sem esperar).

### Occlusion culling

`RenderSettings::occlusionCulling`, ligado por padrão. Em duas fases, para que nada apareça atrasado:
1. as esferas são testadas contra a pirâmide de profundidade (Hi-Z) do frame anterior de cada view, deslocadas pelo quanto a origem da câmera andou, e as que passam são desenhadas;
2. a pirâmide é refeita com a profundidade desse primeiro desenho (`hiz.comp`: o mais distante de cada bloco, nível por nível, num buffer);
3. só as rejeitadas na fase 1 são testadas de novo, e as visíveis são desenhadas num passe "Forward (late)", junto com os transparentes.

`Sandbox --no-cull` desliga todo o culling e `--no-occlusion` só o de oclusão, para comparar; o cenário **Occlusion** põe um muro na frente de uma cidade de 900 blocos (das 1802 instâncias, 82 são desenhadas).

### Depth prepass

`RenderSettings::depthPrepass`, desligado por padrão. Os grupos que passam pelo culling na GPU, exceto os recortados, desenham antes só a profundidade, com os mesmos comandos indiretos. O forward a carrega e testa `LessEqual` (`invariant gl_Position` garante a mesma profundidade), então os pixels escondidos são rejeitados antes de sombrear. A imagem é idêntica. Nas cenas do Sandbox, com pouca sobreposição, o ganho fica entre 0 e 7% a 1080p; compensa com sombreamento pesado e muita sobreposição. Um material de jogo opaco que use `discard` por conta própria não deve ligar isso. `Sandbox --prepass` liga a opção.

## Sombras

### Por ray query

Sombras por ray query no fragment shader (sol e point lights), num pipeline-variante (`forward_rq.frag`, e a variante `rq` de cada material do jogo). Em GPUs sem RT, o pipeline raster normal é usado sem nenhuma mudança no código do jogo.

### Sol sem ray tracing: shadow maps em cascata

Usados quando não há ray tracing, ou com `RenderSettings::rayTracedShadows` desligado (`Sandbox --no-rt` força esse caminho). `RenderSettings::shadowMaps = false` os desliga.

- **Cascatas:** 4, num atlas de profundidade (`shadowMapSize`, padrão 2048 por cascata) até `shadowDistance` (padrão 120 m), divisões práticas entre log e linear, cada cascata numa esfera estável (sem tremer ao girar a câmera) com o centro preso aos texels em coordenadas de mundo, PCF 3×3 e deslocamento pela normal contra acne.
- **O que projeta:** cada cascata desenha só os objetos cuja esfera envolvente alcança o volume dela. Projetam sombra as malhas com esqueleto (mesmo vertex shader) e as recortadas respeitam o alfa (`shadow.frag`); as transparentes (`Blend`) não projetam.
- **Transições:** no fim de cada cascata (`shadowCascadeBlend`, padrão 15% do comprimento dela) a sombra se mistura com a seguinte, e a última some aos poucos até `shadowDistance`: não aparece a borda onde uma cascata termina.

### Point lights sem ray tracing: cubos

Shadow maps de cubo para as luzes mais próximas da câmera (`maxPointShadows`, padrão 4; `pointShadowMapSize`, padrão 512 por face). Cada luz ocupa uma linha de um atlas transitório, com 6 faces de 90°, e desenha só os objetos dentro do seu raio. O shader escolhe a face e a profundidade analiticamente, com PCF 3×3 e deslocamento pela normal. `PointLightComponent::castShadows` desliga a sombra de uma luz (também no ray tracing). O sandbox tem o cenário **Point lights** (três luzes coloridas girando entre pilares).

## Anti-aliasing

`RenderSettings::antiAliasing` escolhe entre FXAA (o padrão), TAA e nenhum (`AntiAliasing::None`, ou `Sandbox --no-aa`).

### FXAA

O tonemap escreve numa textura RGBA8 transitória e o FXAA (como o FXAA 3.11 de Lottes, qualidade de PC) suaviza as bordas ao escrever a saída. Ele acha as bordas pelo contraste da luma, procura as duas pontas de cada uma e mistura através dela, com um ajuste para detalhes de um pixel (`fxaaSubpixel`). As linhas de debug e os passes `AfterTonemap` vêm depois, nítidos.

### TAA

`AntiAliasing::TAA`: anti-aliasing temporal.
- A cada frame, a projeção se desloca uma fração de pixel (sequência Halton 2, 3 com 8 posições, `FrameData::jitter`). As linhas de debug descontam o deslocamento e não tremem.
- O passe forward ganha uma terceira saída, os **vetores de movimento** (`outMotion` em `nova/material.glsl`). Cada instância leva o transform do frame anterior (`InstanceData::prevModel`), que a view guarda por `DrawItem::objectKey` (a Scene usa o UUID da entidade), e a câmera leva a view-projection anterior sem jitter, já vista da origem atual. O céu se move só com a rotação da câmera. Nas malhas com esqueleto, os ossos também contam: a view guarda as matrizes deles por objeto, e o vertex shader refaz a pose do frame anterior (`DrawPush::prevJoints`).
- O resolve (`taa.frag`, logo depois do SSAO, em HDR) lê o histórico onde o pixel estava no frame anterior, com filtro Catmull-Rom. O movimento vem da superfície mais próxima na vizinhança 3 × 3, para que as bordas de objetos em movimento o acompanhem. O histórico é recortado pela faixa de cores da vizinhança atual (média ± desvio padrão em YCoCg), o que elimina rastros e o que reaparece atrás de objetos, e é misturado após um tonemap reversível. `taaFeedback` (0,1) é o peso de cada frame novo e cresce com a velocidade.
- O histórico fica em duas texturas por view, usadas em alternância, e recomeça quando a view muda de tamanho ou não é desenhada num frame.
- `DebugView::Motion` mostra os vetores de movimento. `Sandbox --taa` liga, e `--debug-view 5` mostra o movimento.
- Com TAA, o padrão de amostras do SSAO gira a cada frame, e o acúmulo dilui o ruído.

## Bloom

`RenderSettings::bloom`, ligado por padrão. É como no Call of Duty: Advanced Warfare (Jimenez):
- uma cadeia de imagens de metade do tamanho (`bloomLevels`, 6), cada uma com um filtro de 13 amostras da anterior; a primeira usa a média de Karis, para que pixels isolados muito brilhantes não pisquem;
- a volta para cima soma, em cada nível, um filtro tenda 3×3 do nível menor (`bloomRadius`);
- o resultado é misturado ao HDR no tonemap (`bloomStrength`, padrão 0,04). Sem limiar, tudo brilha um pouco, como numa lente real; `bloomThreshold` > 0 limita o efeito ao que passa desse brilho, com transição suave;
- todas as imagens são transitórias do render graph, e o painel Renderer do editor tem os controles. `Sandbox --no-bloom` desliga para comparar.

## SSAO

A oclusão ambiente em espaço de tela (`RenderSettings::ssao`, ligada por padrão):
- o passe forward tem uma segunda saída, a parte da luz ambiente em cada pixel (`outAmbient` em `nova/material.glsl`; materiais do jogo a recebem sem mudar nada);
- `ssao.frag` calcula a oclusão só a partir da profundidade, porque o renderer forward não guarda normais: posições e normais são reconstruídas dela. São 16 amostras no hemisfério da normal, até `ssaoRadius` (0,5 m), giradas por pixel, em **meia resolução** (um quarto dos pixels: a 1080p, o SSAO custa cerca de 0,3 ms);
- outro passe desfoca a oclusão em 3 × 3 texels de meia resolução de profundidade parecida e escurece só a parte ambiente da imagem (`ssaoIntensity`). Sol e point lights continuam com as próprias sombras;
- `DebugView::AmbientOcclusion` mostra a oclusão. `Sandbox --no-ssao` desliga a opção, e `--debug-view 4` mostra a oclusão;
- sem SSAO, a segunda saída fica sem textura (`DeviceCaps::unusedAttachments`, `VK_EXT_dynamic_rendering_unused_attachments`). Nas GPUs sem essa extensão, ela recebe uma textura transitória que ninguém lê.

## Exposição automática

A adaptação do olho (`RenderSettings::autoExposure`, desligada por padrão):
- cada view mede a própria imagem HDR antes do tonemap (`exposure.comp`): um histograma de 256 faixas do log da luminância, de 2⁻¹² a 2¹², montado em memória compartilhada;
- a média sai dos pixels entre 40% e 95% do histograma, então nem as sombras nem alguns pontos muito brilhantes decidem sozinhos;
- a exposição vai aos poucos (`autoExposureSpeed`, 1,5/s) até a que leva essa média a `autoExposureKey` (0,18, cinza médio), dentro de `autoExposureMin`..`autoExposureMax`;
- o estado fica num buffer da view, e o tonemap o lê direto na GPU, sem esperar a CPU. `exposure` continua valendo, como compensação por cima;
- `RenderStats::autoExposure` traz o valor escolhido (lido de volta alguns frames depois), e o painel Renderer mostra os controles. `Sandbox --auto-exposure` liga a opção.

## Ray tracing

### Estruturas de aceleração

- detecção das capacidades (`DeviceCaps::rayQuery`, `rayTracingPipeline`) e ativação automática das extensões;
- uma **BLAS** por mesh, criada junto com a mesh e **compactada** (construída com `ALLOW_COMPACTION`, copiada para uma estrutura do tamanho compactado; nas malhas do Sandbox, 2,0 MB viram 0,7 MB). As BLAS das malhas com esqueleto continuam atualizáveis (refit);
- uma **TLAS** por frame em voo, refeita a cada frame a partir das instâncias da cena: com o mesmo número de instâncias do último build, ela é **atualizada** (refit, bem mais barato), com um build completo a cada 16 frames para a árvore não degradar com o movimento. Na cena Occlusion (1802 instâncias), o frame a 1080p caiu de 1,22 para 0,97 ms;

### Pipeline de ray tracing

`DeviceCaps::rayTracingPipeline`:

- `rhi::RayTracingPipelineDesc` tem um raygen, os misses (por índice) e os hit groups (`HitGroupDesc`: closest hit e/ou any hit). `Device::createRayTracingPipeline` monta junto a shader binding table, com cada região no alinhamento de base, e `CommandList::traceRays(w, h)` dispara o pipeline ligado;
- `Device::storageIndex` dá o índice dos storage images bindless (set 0, binding 1);
- as barreiras de estruturas de aceleração e de imagens incluem os shaders de RT;
- `nova/raytracing.glsl` traz o push (`gpu::RtPush`), os payloads, os dois tipos de raio (primário e sombra: `sbtRecordOffset` = tipo, stride 2), a superfície atingida (`nova_hitSurface`) e o teste de alfa dos recortados;
- a BRDF e o céu ficaram em `nova/brdf.glsl` e `nova/sky.glsl`, usados pela rasterização e pelos raios.

### Visualização traçada

A imagem inteira sai do pipeline de RT, como referência para a rasterizada (`DebugView::RayTraced`, ou "Ray traced (reference)" no painel Renderer; `Sandbox --debug-view 6`).

- Cada pixel dispara um raio primário. O closest hit lê o triângulo e o material (cor base e textura, xadrez, metálico/rugosidade, emissivo) e lança raios de sombra para o sol e para cada point light. O any hit deixa passar o que é transparente nos materiais recortados, e o miss mostra o céu.
- A TLAS é construída também sem as sombras por ray query. As malhas com esqueleto aparecem na pose, porque a instância aponta para os vértices deformados.

### Path tracer de referência

Iluminação global sobre o mesmo pipeline de RT, em `pt_reference.rgen` (`DebugView::PathTraced`, ou "Path traced (reference)" no painel Renderer; `Sandbox --debug-view 7 --paused`).

- A cada frame, cada pixel ganha um caminho, que começa num ponto aleatório do pixel e quica até `pathTracerBounces` vezes (padrão 4).
- Em cada ponto atingido, o sol e as point lights são amostrados diretamente com raios de sombra. A próxima direção sai da BRDF: lóbulo especular GGX ou difuso por cosseno, escolhidos pela refletância de Fresnel. A partir do 3º quique, a roleta russa corta caminhos fracos sem viés.
- Quem escapa vê o céu. O disco do sol só conta no raio da câmera, porque nos quiques o sol já entrou pela amostragem direta. Como luz, o céu é escalado por `ambientIntensity`, como a luz ambiente da rasterização, para que as duas imagens sejam comparáveis. Superfícies emissivas iluminam o que o caminho encontra.
- A média fica num RGBA32F por view e recomeça quando muda algo que ela vê: câmera, objetos, materiais, ossos, luzes, céu ou opções (uma chave FNV de tudo isso). Ela para em `pathTracerMaxSamples` (4096), e `RenderStats::pathSamples` traz a contagem.
- Converge quando a cena está parada; com física rodando, recomeça a cada frame. O TAA não se aplica a essa visualização.

### Shaders de RT do jogo

`.rgen`, `.rmiss`, `.rchit` e `.rahit` vêm da `ShaderLibrary`, compilados em runtime com recarga a quente, ou pré-compilados com `nova_add_game_shaders`. `Renderer::rayTracingPipeline(RayTracingShaders)` monta o pipeline e a shader binding table, guarda em cache e reconstrói quando algum shader recarrega. Os passes do jogo (`addRenderPasses`) recebem `RenderGraphFrame::tlas` e `instances`, e o push padrão (`gpu::RtPush`, em `nova/raytracing.glsl`) tem `inputs[4]` (índices bindless) e `params` livres para o jogo. `RenderSettings::rayTracingScene` constrói a TLAS mesmo quando a engine não traça nada. O `rt_alpha.rahit` e o `rt_shadow.rmiss` da engine podem ser reaproveitados como shaders pré-compilados.

```cpp
nova::RayTracingShaders ao;
ao.rayGen = renderer().shaders().load("rtao.rgen");
ao.miss = {renderer().shaders().load("rtao.rmiss")};
ao.hitGroups = {{{}, renderer().shaders().load("rt_alpha.rahit", {.source = nova::ShaderSource::Precompiled})}};
renderer().settings().rayTracingScene = true;
renderer().addRenderPasses(nova::RenderStage::BeforeTaa, [&](nova::RenderGraphFrame& f) {
    auto pipeline = renderer().rayTracingPipeline(ao);
    if (!pipeline || !f.tlas) return;
    // f.graph.addPass(...).sample(f.color).storage(out).execute(... ctx.cmd.traceRays(w, h) ...)
});
```

O Sandbox tem um exemplo completo: AO traçado por raios com shaders próprios (`sandbox/shaders/rtao.*`), em `BeforeTaa` (com TAA, o ruído dele some), ligado com a tecla **O**, o checkbox "RT AO" ou `--rtao`.

### Reflexos e AO por ray query

No passe forward, na variante `rq` dos materiais, com as sombras traçadas ligadas:

- `RenderSettings::rayTracedReflections` (ligado por padrão) lança um raio por pixel em torno da direção do espelho, espalhado pela rugosidade (um meio-vetor GGX; o TAA média o ruído).
- No ponto atingido, a superfície é iluminada de forma simples: cor base e textura, xadrez, sol com raio de sombra, ambiente e emissivo, como difusa. Sem acerto, vem o céu. A luz volta pesada pelo Fresnel e entra no lugar da aproximação especular da luz ambiente, sumindo aos poucos até `reflectionMaxRoughness` (0,5).
- `RenderSettings::rayTracedAo` (desligado por padrão) troca o SSAO por `rayTracedAoRays` raios curtos (2, até `rayTracedAoRadius`) no hemisfério. Com TAA, o padrão gira a cada frame.
- Ficam no painel Renderer; no Sandbox, `--no-reflections` e `--rq-ao`. O cenário **Surfaces** tem a bola de metal com faixas de rugosidade, do espelho ao áspero.

## Medir e capturar

**Tempo de GPU por passe:** `CommandList::beginGpuTimer(nome)` / `endGpuTimer()` medem trechos de comandos com timestamps (aninháveis; `DeviceCaps::gpuTimers`), e `Device::gpuTimings()` devolve os do último frame concluído, lidos sem esperar a GPU. O render graph mede cada passe dentro de um `Render` por view, e a `Application` mede a interface (`UI`). O painel Renderer mostra a árvore (`GPU time`), e `Sandbox --frames` registra a média por frame de cada passe.

`RenderStats` traz os passes executados e descartados, as texturas transitórias e o tempo de CPU gasto montando e gravando o frame (`cpuMs`), e `Renderer::lastGraph()` descreve o último frame, um passe por linha. O painel **Renderer** do editor e o sandbox mostram as duas coisas. A compilação do graph não precisa de GPU e tem testes próprios (`tests/RenderGraphTests.cpp`).

**Captura:** `Renderer::captureNextFrame("shot.png")` grava a saída da próxima renderização, depois do tonemap e com as linhas de debug, num PNG, assim que a GPU termina. `Sandbox --frames 120 --screenshot shot.png` usa isso.

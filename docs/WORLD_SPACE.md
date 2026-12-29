# Espaço do mundo: posições, ponto fixo e streaming

Como a engine representa posições, tempo e estado da simulação. Em resumo:
- `GlobalPosition` e `GlobalOffset` são `int64` em ponto fixo (Q45.18): a mesma precisão em qualquer lugar do mundo.
- O mundo é **sempre circular**, com um tamanho por eixo (`WorldSize`, padrão 16 384 m).
- A física roda em relação a um `WorldOrigin` em grade, e a renderização em relação à câmera.
- O estado da simulação é em ponto fixo, e o tempo é contado em flicks inteiros.
- Mundos grandes podem ser carregados e simulados por blocos em volta do foco.

Os modelos anteriores e os motivos das mudanças estão em [WORLD_SPACE_HISTORY.md](WORLD_SPACE_HISTORY.md).

- [Posições e tamanho do mundo](#posições-e-tamanho-do-mundo) · [Na cena e nos arquivos](#na-cena-e-nos-arquivos)
- [WorldOrigin: a origem da física](#worldorigin-a-origem-da-física) · [Renderização relativa à câmera](#renderização-relativa-à-câmera) · [Renderização na emenda](#renderização-na-emenda-nova_wrap_render_modes)
- [Streaming por blocos](#streaming-por-blocos)
- [Ponto fixo](#ponto-fixo-escalares-vetores-quaternions-e-ângulos) · [Tempo exato](#tempo-exato)
- [Editor](#editor) · [Cenários](#cenários)

## Posições e tamanho do mundo

- **`GlobalPosition`** é um ponto do mundo e **`GlobalOffset`** um deslocamento entre pontos: três `int64` em **Q45.18**. O passo é 2⁻¹⁸ m (≈ 3,8 µm), o menor movimento que importa para a física.
- **`WorldSize`** (`math/WorldSpace.h`) guarda o tamanho de cada eixo, em passos pares. O padrão é 16 384 m (2³² passos) e a faixa vai de 1 m a 2⁴⁰ m. Todo eixo dá a volta: sair por um lado é entrar pelo outro.
- Um tamanho fica **ativo** de cada vez (`WorldSize::active()`, `ScopedWorldSize`), e a aritmética dá a volta nele:
  - as coordenadas ficam sempre em [−L/2, L/2);
  - `b − a` é o caminho mais curto e `a + (b − a) == b`, bit a bit;
  - `lerp`, `distance` e o resto do código seguem certos perto da emenda sem cuidado especial.
- **Metros só nas bordas:** números e `glm::vec3` em metros entram direto e são arredondados para o passo; `toMeters()` devolve `double` e `toVec3()` devolve `float`, para geometria local, física e GPU.
- `lengthSquared()` é exato até 2³¹ passos por eixo (8 km) e satura além disso. `compareLength`, `isShorterThan` e `isWithin` caem para `double` nesses casos.
- **Unidades métricas** (`math/Units.h`): `LengthUnit`, `convertLength` e `readableUnit` (escolhe a unidade para exibir). Posições e deslocamentos convertem direto com `fromUnits` e `toUnits`.

```cpp
scene.setWorldSize(nova::WorldSize::meters(50000, 0, 50000)); // X e Z com 50 km; 0 = o padrão

nova::GlobalPosition p{1250.0, 12.5, -30.0};   // metros
p += velocity * dt;                            // float em metros → passos inteiros
nova::GlobalOffset d = enemy - p;              // exato, pelo caminho mais curto
double km = d.length(nova::LengthUnit::Kilometer);
```

## Na cena e nos arquivos

- `TransformComponent::position` é um `GlobalPosition`. Para desenhar ou medir perto de um ponto, `matrixRelativeTo(origem)` é exata; `matrix()` é absoluta em `float` e perde precisão longe da origem.
- A cena ativa o próprio tamanho de mundo (`update`, `buildRenderScene`, a simulação). `Scene::setWorldSize` leva toda posição para dentro do mundo novo. `Scene::activateWorld()` serve para quem mexe em posições de uma cena que não foi a última atualizada.
- `Script::onWorldWrap(WorldWrapHit{axis, side})` avisa quando a física leva um corpo dinâmico ou um personagem através de uma emenda.
- `Scene::stateHash()` resume posições, rotações, escalas e velocidades em ordem de UUID, para detectar dessincronização em lockstep ou validar replays.
- **Arquivos:** gravam metros. Acima de 2⁵³ passos por eixo (3,4×10¹⁰ m), em que o `double` deixa de ser exato, gravam também `{"steps": [...]}`, que é exato. O tamanho do mundo vai no bloco `"world"`.
- **Prefabs** guardam deslocamentos a partir da primeira entidade e são instanciados em qualquer `GlobalPosition`.
- **Arquivos antigos:** com `"edge": "Barrier"`, carregam como mundos circulares do mesmo tamanho, com um aviso no log; os do formato com `"unit"` e `"boundary"` carregam no mundo padrão.

## WorldOrigin: a origem da física
- `math/WorldOrigin.h`: uma `GlobalPosition` `int64` que fica sempre numa **grade de células**. A
  célula é uma potência de 2 de passos, no máximo 256 m e no máximo 1/8 do eixo (4 m num mundo de
  48 m).
- A origem segue o foco (`setPhysicsFocus`, ou a câmera principal) com histerese: só se move quando
  o foco passa de 5/8 de célula, e vai para a célula sob o foco. O deslocamento é um número inteiro
  de células, exato em inteiro e em `float`.
- Com células de 256 m, a origem fica a no máximo 160 m do foco, onde o `float` tem passo de 15 µm
  ou menos.
- O Jolt recebe `p − origem` em `float`. `Scene::worldOrigin()` informa a origem atual, e
  `Scene::setWorldOrigin(p)` a fixa (com `std::nullopt`, ela volta a seguir o foco).
- Cada corpo vai para a cópia mais próxima da origem, eixo por eixo, com o seu `L`. Assim, em
  qualquer tamanho de mundo, os dois lados de uma emenda são vizinhos para o Jolt, que **colide
  através da emenda**.
- **Corpos fantasma:** a janela `float` tem uma emenda própria, a meia volta da origem. Num mundo
  pequeno ela cai no meio da ação. Por isso, nos eixos de até 2048 m, os corpos estáticos ganham
  cópias a ±L, para o chão e as paredes existirem dos dois lados dela. As cópias fazem parte da
  forma do próprio corpo (uma forma composta), não são corpos à parte: algo que rola de uma cópia
  para a próxima continua no mesmo corpo, onde o Jolt remove as quinas internas.
  A forma é refeita quando o tamanho do mundo ou a rotação do corpo mudam.
- **Chão nos cenários:** um único corpo de chão por cenário (os ladrilhos são só desenho). Um
  colisor por ladrilho dá a mesma batida em cada junta.
- **Limite:** dois corpos dinâmicos de lados opostos da emenda da janela não colidem entre si. Com
  o foco perto da ação, essa emenda fica a meio mundo dela. Um corpo maior que L/2 pode encostar na
  própria cópia.

## Renderização relativa à câmera

- `CameraData` tem uma `origin` (`GlobalPosition`); `CameraData::relative` e `relativeLookAt` fazem do olho a origem. Tudo na `RenderScene` (transforms, luzes, TLAS) é medido a partir dela, então a GPU só vê `float` pequenos.
- **Shaders:** `s.relativePos` é a posição relativa à câmera, exata, e é a que a iluminação usa. `s.worldPos` é a posição de mundo **módulo 4096 m** (`NOVA_WORLD_TILE`), contínua para padrões cujo período divide 4096 m.
- **`DebugDraw`** recebe `GlobalPosition` e guarda as linhas relativas a uma origem própria (a câmera do frame anterior); o renderer corrige a diferença para a câmera atual.
- **Editor:** o raio do mouse, o picking e o ponto onde os assets são soltos usam posições exatas.

## Renderização na emenda (`NOVA_WRAP_RENDER_MODES`)
- Tudo continua relativo à câmera: cada objeto é posto na cópia mais próxima dela, pela sua origem.
  Um objeto que cruza a emenda do outro lado da câmera, a meia volta, aparece inteiro de um lado só.
- A opção de CMake `NOVA_WRAP_RENDER_MODES` vem **ligada** por padrão (os presets também a ligam).
  Desligada, não há código novo no shader e cada objeto aparece na cópia mais próxima da câmera; o
  preset `windows-vs2022-nowrap` compila assim em `build-nowrap/` (os testes rodam nos dois).
  Ligada, `RenderSettings::wrapShift` escolhe:
  - **`Triangle`** (padrão): cada objeto cuja esfera envolvente cruza a borda da volta da câmera é
    desenhado sem índice. O `forward.vert` lê os três vértices do triângulo e leva o triângulo
    inteiro para a volta do seu centróide, então o objeto aparece em parte de cada lado. O corte
    segue as arestas, e um triângulo grande vai inteiro para um lado; malhas subdivididas (o
    `MeshData::plane(1, 32)` do sandbox) cortam bem.
  - **`Object`**: o comportamento sem a opção.
  - **`Split`**: o objeto é desenhado também na cópia a uma volta (quatro cópias num canto), e cada
    cópia é recortada exatamente na emenda com `gl_ClipDistance`. Sem o recurso `shaderClipDistance`,
    o modo cai para `Triangle`. O TLAS recebe só o objeto inteiro, uma vez (sem as cópias).
  - **`Crop`**: o objeto é desenhado uma vez, recortado nas bordas de uma volta só; o que passa dela
    não é desenhado. `RenderSettings::wrapCrop` escolhe a volta:
    - **`World`** (padrão): a volta do próprio mundo, fixa (de −L/2 a +L/2 em cada eixo circular).
      Cada objeto vai para a cópia cuja origem está nela (onde o transform diz), e o que sobra além
      de uma emenda é cortado. O mundo aparece como uma maquete, parada no lugar.
    - **`Camera`**: a volta em volta da câmera; o corte fica a meia volta dela e anda com ela.
    No `Crop` não há voltas extras. Sem `shaderClipDistance`, o modo cai para `Object`. Limites: as
    partes cortadas continuam fazendo sombra por ray tracing (o TLAS vê o objeto inteiro), e o corte
    mostra o objeto oco (sem tampa).
- `RenderSettings::wrapRepeat` desenha mais `n` voltas de cada lado, nos eixos circulares e com
  frustum culling por cópia. Um mundo pequeno se repete até o horizonte.
- `RenderSettings::wrapRepeatAxes` escolhe, eixo por eixo, onde as voltas extras se repetem. O
  padrão é X e Z: num mundo circular também em Y, repetir Y empilha chão sobre chão, e a cópia de
  cima faz sombra no de baixo. No Tiny world, o painel tem uma caixa por eixo.
- A lógica das instâncias fica em `renderer/WrapInstances.h` (`expandWrapInstances`). É o mesmo
  código nos dois builds e tem teste sem GPU.
- Layouts, nos dois builds: `FrameData::wrapSize`, `DrawPush::indices` e
  `InstanceData::extra.yzw` (o centro da volta da cópia). A versão do cache de shaders subiu.
- **Limites:**
  - no modo `Triangle`, a sombra por ray tracing (BLAS por objeto) segue a origem da malha;
  - no modo `Split`, as sombras por ray tracing usam cada objeto inteiro, como no modo `Object` (as cópias do recorte ficam fora do TLAS);
  - padrões de `s.worldPos` só são contínuos através da emenda quando o período divide L.
- **Picking:** o editor escolhe o que a imagem mostra. `PickOptions::view` leva a câmera e as opções
  com que a imagem foi desenhada (`drawnWrapOptions(renderer, ...)`), e o picking passa pelo mesmo
  `expandWrapInstances` do renderer. Cada cópia é testada como o shader a põe: no `Triangle`, cada
  triângulo na volta do seu centróide; no `Split` e no `Crop`, só o que fica dentro da volta da
  cópia (o que foi cortado não é escolhido, e um triângulo atrás dele pode ser). As voltas extras
  também são escolhidas. Clicar em qualquer cópia seleciona a entidade, e `PickHit::point` é o
  ponto no mundo. As malhas vêm da mesma lista do renderer (`buildRenderScene`): as mesmas
  entidades, na mesma ordem, na pose desenhada entre dois passos da física e com as juntas do
  skinning. Luzes, câmeras e entidades sem malha seguem na cópia mais próxima da câmera.
  - **Limite:** os vertex shaders de material não rodam na CPU. Uma malha deformada pelo shader é
    escolhida na forma original e, no `Triangle`, um triângulo vai para a volta do centróide sem a
    deformação.
- Conferido em GPU (AMD, validação Vulkan ligada) no cenário "Tiny circular world": os três modos e
  as voltas extras desenham sem erro.

## Streaming por blocos
`scene/Chunks.h` e `scene/SceneChunks.cpp`; desligado por padrão (`Scene::setChunkStreaming`).

- **Grade:** blocos de 256 m (`ChunkSettings::size`, o tamanho da célula da `WorldOrigin`), nos eixos
  escolhidos em `ChunkSettings::axes`: só X, X e Z (o padrão), X e Y, os três... Um eixo não
  subdividido é um bloco só. `Scene::chunkOf(p)` dá o `ChunkCoord`; as distâncias entre blocos saem de
  `GlobalOffset`s (o caminho mais curto), então a emenda do mundo circular não precisa de cuidado.
- **Anéis em volta do bloco do foco** (o foco da física: `setPhysicsFocus`, ou a câmera principal):
  - **física** (`physicsRadius` = 1, 3×3): corpos, personagens e juntas simulam. Os de fora ficam
    **dormentes**: saem do Jolt, a pose fica no transform e as velocidades na cena
    (`linearVelocity`/`setLinearVelocity` leem e escrevem nelas), e voltam como estavam. As juntas
    esperam os dois corpos e são refeitas;
  - **carregado** (`loadRadius` = 2, 5×5): todo bloco nele é carregado, o mais perto primeiro, no
    máximo `loadsPerFrame` por update;
  - **mantido** (`unloadRadius` = 3, 7×7): um bloco carregado só descarrega depois de `unloadDelay`
    (2 s) fora dele.
- **Histerese:** o bloco do foco só muda quando o foco passa 1/8 de bloco da divisa. Andar de um lado
  para o outro numa divisa não carrega, descarrega nem acorda nada.
- **Conteúdo é do jogo:** `Scene::setChunkSource({load, unload})`. `load` cria as entidades do bloco e
  as marca com `StreamedComponent`. Ao descarregar, `unload` é chamado antes, para salvar o que mudou, e
  as entidades marcadas que estão no bloco nesse momento (onde estão, não onde nasceram) são
  destruídas. `StreamedComponent::unload = false` segura uma entidade (algo que o jogador carrega);
  entidades sem o componente nunca descarregam. Uma entidade marcada que vai parar além do anel
  mantido, num bloco não carregado, é destruída.
- **Grade nova ou cena limpa:** mudar o tamanho do bloco ou os eixos descarrega todos os blocos pela
  grade antiga (com `unload`), e a nova carrega de novo em volta do foco. `Scene::clear()` (que o
  carregamento de uma cena e a volta do Play usam) esquece os blocos carregados e a fila, e eles
  carregam de novo.
- Testes em `tests/ChunkTests.cpp`: grade e eixos, ordem e orçamento de carga, a emenda, histerese,
  descarga com atraso, dormência de corpos (pose e velocidades exatas), de personagens e de juntas.
- **Editor:** o painel World liga o streaming e mexe nas suas opções (ajuste de execução, não salvo
  com a cena) e mostra um mapa dos blocos em volta do foco: verde simula, azul está carregado, âmbar
  está saindo (fora do anel mantido), roxo está sendo preparado, escuro não está carregado; o bloco
  do foco tem borda branca. "Loader threads" escolhe as threads de carga.
- **Carga assíncrona:** a fonte pode se dividir em `prepare(coord)`, que roda numa thread de carga
  (`ChunkSettings::loaderThreads`, 1 por padrão), sem acesso à cena, e devolve os dados do bloco, e
  `apply(scene, coord, dados)`, que cria as entidades na thread do update. `ChunkSource::async<T>`
  dá os dados tipados. Com `prepare`, o `load` não é usado.
  - Todos os blocos que faltam no anel carregado entram na fila de uma vez, o mais perto primeiro; os
    prontos são aplicados o mais perto primeiro, no máximo `loadsPerFrame` por update.
    `isChunkLoading`/`loadingChunkCount` mostram os que estão a caminho.
  - Um bloco que sai do anel mantido antes de ser aplicado é descartado (se ainda não começou, nem é
    preparado). Trocar a fonte, desligar o streaming ou mudar as threads também descarta a fila; a
    cena, ao ser destruída, espera só o que está rodando.
  - O que o `prepare` lança vai para o log e o bloco fica vazio (carregado, sem `apply`).
  - Em que frame um bloco aparece depende das threads. Para lockstep ou replays, use
    `loaderThreads = 0` (o `prepare` roda no update, na mesma ordem do `load`) ou o `load`.

## Ponto fixo: escalares, vetores, quaternions e ângulos

O estado da simulação é em ponto fixo. A conversão para `float` acontece só nas fronteiras: Jolt, renderer e ImGui.

- **`math/Scalar.h`**: `Fixed<Int, F>` para `i8`, `i16`, `i32` (sobre o `fpm`) e `i64` (próprio: soma,
  subtração, comparação e conversão; sem produto, que pediria 128 bits). `Q<I, F>` dá o formato pelos
  bits inteiros e fracionários. `mul`/`div`/`convert` misturam tamanhos.
- **Dimensões**: cada grandeza é um tipo próprio (`Fixed<Int, F, Tag>`), mesmo quando o formato
  coincide (`Restitution` e `Unit` são Q1.30 e não se misturam). A precisão sai da regra (o menor passo
  move no máximo 3,8 µm em 1/60 s) e o tamanho é o menor inteiro que cobre a faixa; os bits que sobram
  vão para a fração. `Length` Q13.18, `Distance` Q14.17, `GlobalLength` Q45.18, `Speed` Q14.17,
  `Acceleration` Q11.20, `Mass` Q17.14, `Force` Q23.8, `Unit` Q1.30, `Scale` Q11.20, `Friction` Q5.10
  (16 bits), `Restitution` Q1.30, `Damping` Q10.21, `GravityFactor` Q5.10 (16 bits), `Frequency`
  Q11.20, `DampingRatio` Q1.14 (16 bits). O que não é estado da
  simulação (intensidade de luz, velocidade de animação, razões calculadas no caminho, a tangente) é
  `float`/`double`.
- **`Angle`**: `u32` em frações de volta (2³² = 2π, passo 1,46×10⁻⁹ rad). Dá a volta sozinho, sem
  resto nem estouro; lido com sinal fica em [−π, π), e as comparações usam essa leitura. `Angle16`
  guarda 16 bits para rede e arquivos compactos.
- **`AngleSpeed`**: tipo próprio, em voltas/s Q6.25 (±64 voltas/s ≈ 400 rad/s, passo 1,9×10⁻⁷ rad/s,
  dentro da regra dos 3,8 µm a 1 km). Só se constrói com a unidade (`fromDegreesPerSecond(90)`), e
  `angleTurned(speed, flicks)` integra exatamente.
- **`math/Trig.h`**: seno, cosseno, tangente e inversas de `Angle`. Por padrão (opção de CMake
  `NOVA_TRIG_STD=ON`) converte o ponto fixo para `float` e chama a biblioteca padrão (`std::sin`,
  `std::atan2`...): erro de ~10⁻⁷, e `acos` não distingue de 0 ângulos abaixo de ~0,02°. O quadrante e
  o octante vêm dos bits (múltiplos de 90° exatos), mas os mesmos bits entre plataformas não são
  garantidos e os testes não conferem os hashes de referência. Expressões `constexpr` usam sempre a
  versão inteira. Com `NOVA_TRIG_STD=OFF`, tudo é aritmética inteira, sem a
  biblioteca padrão: os mesmos bits em qualquer compilador e plataforma. O quadrante e o octante vêm
  dos bits do ângulo (múltiplos de 90° são exatos, e `sin(a)` é `cos(90° − a)` bit a bit); dentro do
  octante, um polinômio de Taylor em Q1.63 (erro de ~10⁻¹⁴) arredondado para `Unit`, que dá o valor
  Q1.30 mais próximo do verdadeiro. `atan2`, `atan`, `asin` e `acos` são CORDIC em inteiros de 61
  bits, a um passo de `Angle` do ângulo verdadeiro, com eixos e diagonais exatos. As constantes (π/2
  e a tabela do CORDIC) foram calculadas com aritmética inteira exata. O teste `trig` confere um hash
  de referência dos resultados, que uma reimplementação independente (inteiros de precisão
  arbitrária) também reproduz.
- **`math/Vec3.h`**: `Vec3<T>` para qualquer `Fixed` (e `EulerAngles = Vec3<Angle>`).
- **`math/Quat.h`**: `QuatT<T>` (`Quat` = Q1.30, `Quat16` = Q1.14) com
  `EulerOrder`, `fromEuler`/`toEuler` nas seis ordens, `slerp`, `nlerp`, `angleBetween`,
  `rotateTowards`, `renormalized`, além de eixo-ângulo, composição e rotação de vetores.

Câmera (`fovY` em `Angle`, distâncias em `Length`/`Distance`), luzes (raio em `Length`; a intensidade é `float`, dado de render), `RotatorComponent`
(`AngleSpeed`), limites e motor da hinge (`angleMin`/`angleMax`, `motorSpeed`/`motorAngle`) e o
`maxSlope` do personagem são em ponto fixo, assim como o `LocalTransform` das hierarquias (posição em
`GlobalLengthVec` Q45.18, que cabe qualquer offset, rotação `Quat`, escala `ScaleVec`; só o giro de
offsets acima de 8 km passa por `double`). As cenas estão na versão 2 (ângulos em graus, velocidades
angulares em graus/s); as de versão 1 são migradas na leitura.

A animação também é em ponto fixo: o tempo de cada clipe é um `Duration` (avançar, dar a volta e parar nas pontas são
exatos em flicks; clipes sincronizados seguem a fase com um arredondamento ao flick), os pesos são
`Weight` (Q7.24, até 128: pesos relativos) e os fades `WeightRate` (Q10.21 por segundo, integrados em flicks com uma divisão
exata). `playAnimation` recebe o fade como `Duration` e `blendAnimation` um `Weight`. As chaves dos
clipes continuam `float` (vêm do glTF) e a mistura é feita em `double`, quantizada uma vez no
`LocalTransform`; a velocidade de reprodução é um `float`.

### Determinismo do que ficou em `double`
O que ainda passa por `double` (mistura da animação, a matriz dos ângulos de Euler, offsets de mais
de 8 km) é IEEE: soma, multiplicação, divisão e raiz dão os mesmos bits em qualquer lugar, desde que o
compilador não funda operações (FMA) nem as reordene. A engine exige isso: `/fp:precise` no MSVC (que
não contrai sem `/fp:contract`) e `-ffp-contract=off -fno-fast-math` no GCC e no Clang, como opções
públicas de `NovaEngine`. A trigonometria só dá os mesmos bits em qualquer lugar com
`NOVA_TRIG_STD=OFF`: aí `Trig.h` é inteira, e todo caminho da simulação passa por ela. No padrão (`ON`)
esses mesmos caminhos usam a biblioteca padrão em `float`, que não garante isso. O `slerp` (pesos de senos
em Q2.62 e uma divisão exata), o `toEuler` e o `lookAt` (atan2 e asin inteiros a partir dos bits do
`double`), a interpolação das chaves de rotação da animação e o giro dos corpos kinematic entre os
passos de um frame usam essa trigonometria.

Com `NOVA_TRIG_STD=OFF`, o teste `physics` confere dois hashes de estado de referência, iguais em Debug e Release:
- corpos soltos caindo e se empilhando;
- os sistemas em volta deles: um pai que gira (Rotator) e tem escala, com filhos (um deles kinematic,
  empurrando caixas), uma hinge com motor de velocidade e um slider com motor de posição. Antes de
  comparar o hash, o teste confere que a cena faz o que deve (o pai a 270°, o filho no offset, a roda
  na velocidade do motor, o carrinho no alvo).

### API de física da cena em ponto fixo
Scripts falam com a física só em ponto fixo: `addForce`/`addImpulse` em `ForceVec`, velocidades em
`SpeedVec` e `AngleSpeedVec` (`setAngularVelocity`/`angularVelocity`), e as consultas (`raycast`,
`sweep*`, `overlap*`) recebem direções em `UnitVec`, distâncias em `Distance`, raios e meias-alturas em
`Length`, meias-extensões em `LengthVec` e rotações em `Quat`. O `SceneHit` devolve as normais em
`UnitVec` e a distância em `Distance`. Números, `glm::vec3` e `glm::quat` continuam entrando direto
(são quantizados na entrada). O contrato `physics::PhysicsWorld` segue em `float`: é a fronteira com o
motor. O hash de estado inclui também a velocidade angular de cada corpo. O áudio guarda `minDistance`
e `maxDistance` em `Distance`; volume e pitch são `float` (dados de áudio).

### Inspector e literais de unidade
O inspector edita campos em ponto fixo em `double` (um `float` tem 24 bits, menos que a maioria dos
formatos), com tantas casas quanto o formato tem (até 6). Um ângulo de faixa não negativa (o limite
superior da hinge, o campo de visão) é mostrado em [0°, 360°): 180° aparece como 180, não −180.

Cada dimensão tem literais (`nova::literals`, que vem junto com `using namespace nova`): `2.5_m`,
`50_cm`, `3_mm`, `2_km` (um `Distance`), `10_mps`, `36_kmh`, `9.81_mps2`, `70_kg`, `100_N`, `5_Hz`,
`90_deg`, `1.57_rad`, `0.25_turn`, `120_degps`, `3_radps`, `0.5_turnps`, `60_rpm`.

## Tempo exato

O tempo segue o mesmo modelo das posições (`nova/math/Time.h`):

- **Tick = flick** (1/705.600.000 s ≈ 1,42 ns): divide exatamente todas as taxas de quadro (24–240 Hz)
  e de áudio (8–192 kHz). Um `int64` de flicks cobre ±414 anos.
- **`TimePoint`** (instante) e **`Duration`** (intervalo): `b - a` é uma `Duration` exata,
  `a + d` um instante; construtores exatos `milliseconds/seconds/minutes/hours/days(n)` e
  `perSecond(hz)` (`perSecond(60)` = 11.760.000 flicks); `fromSeconds`/`seconds()` em `double`,
  `secondsF()` em `float`; interop com `std::chrono` (`fromChrono`, `toChrono`, tipo `Flicks`).
- **Unidades de tempo** em `Units.h`: `TimeUnit` (ns até dia), `convertTime`, `toSeconds`,
  `fromSeconds`, `readableTimeUnit`, `unitSymbol`.
- **Na engine:** o relógio da cena (`Scene::time()`) é um `TimePoint`; o passo da física
  (`Scene::fixedTimeStep`) é uma `Duration` e o acumulador soma flicks inteiros (60 passos = 1 s
  exato, sem deriva); `Application::frameDuration()` mede o frame direto do relógio do sistema; os
  scripts recebem o tempo exato em `onUpdate(Duration)`, e `onUpdate(float)` é um atalho em segundos. Shaders recebem `nova_time()` dentro de um ciclo de
  1 hora (`Scene::kShaderTimeCycle`, módulo inteiro), então o `float` nunca perde precisão.

## Editor

- **Painel World:** tamanho por eixo, com undo que restaura também as posições, a câmera e o `WorldOrigin` da física. Também controla o [streaming](#streaming-por-blocos).
- ***View/Show World Seams*** desenha as emendas em ciano perto da câmera (as duas, quando o mundo é menor que o alcance).
- A câmera do editor atravessa a emenda sem pulo.

## Cenários
- Sandbox: **Edges: wrap** (60 × 60 m) e **Tiny circular world**, com 48 m em todos os eixos. Este
  tem um chão de uma malha só atravessando a emenda X, sobre um corpo de chão invisível, pilares
  dos dois lados das emendas e uma pilha de caixas sobre elas. É também o teste do **corte nas
  emendas**: uma barra, uma esfera, um cubo girando e uma cápsula atravessam a emenda X. Ao abrir,
  o cenário liga o modo `Split` sem voltas extras. Com a câmera em x = 0, o corte (a meia volta
  dela) cai na própria emenda: a parte próxima termina num corte limpo e a outra é desenhada uma
  volta adiante. Voando com a câmera, o corte desliza pelos objetos, e o painel mostra onde ele
  está. No painel (com a opção ligada) escolhem-se o modo e as voltas em volta. Pela linha de
  comando: `Sandbox --scenario "Tiny circular world" --wrap split|object|triangle|crop|crop-camera --laps N`. O painel também tem o `Crop`, com a escolha entre a volta do mundo e a da câmera.
- Editor (*Game/Scenarios*): Small World (Wrap-around), Torus Seam e Tiny World (48 m). Os três
  rodam sem tela nos `ScenarioTests` (o minúsculo duas vezes, comparando o hash).

# Shaders do jogo

O jogo traz os próprios shaders — **materiais**, **pós-processamento**, **compute** e **ray tracing** (veja [Ray tracing](RENDERER.md#shaders-de-rt-do-jogo)) — e escolhe, por shader, de onde vem o SPIR-V:

| Origem | Como | Quando usar |
|---|---|---|
| **Runtime** | GLSL compilado pela engine (shaderc), com cache em disco e **hot reload** quando o arquivo (ou um `#include`) muda | desenvolvimento, shaders gerados/configuráveis, editor |
| **Pré-compilado** | SPIR-V gerado no build por `nova_add_game_shaders` (glslc), copiado para `<exe>/shaders` | jogo final, sem compilador nem custo de compilação |
| **Auto** (padrão) | runtime se a engine tem o compilador e a fonte existe; senão, pré-compilado | o mesmo código serve aos dois casos |

```cpp
auto& shaders = renderer().shaders();                                  // nova::ShaderLibrary
auto water = shaders.load("assets/shaders/water.frag");                 // Auto
auto blur  = shaders.load("blur.comp", {.source = nova::ShaderSource::Precompiled});
auto gen   = shaders.compile("gen.frag", sourceText, nova::ShaderStage::Fragment); // gerado em memória

// Material: um fragment shader que só altera a superfície; luz, sombras RT e debug views são da engine.
nova::Material m;
m.shader = water;
m.customParams = {0.1f, 0.4f, 0.8f, 2.0f};  // Surface::custom no GLSL
m.customTexture = foamTexture;              // nova_customTexture(uv)

// Pós-processamento: passes em HDR, na ordem, antes da exposição/tonemap.
renderer().settings().postProcess.push_back({.name = "Vignette", .shader = vignette, .params = {0.5f, 1.5f, 0, 0}});

// Compute: pipeline em cache, reconstruído quando o shader recarrega (busque o handle a cada dispatch).
cmd.bindPipeline(renderer().computePipeline(blur));
```

## Materiais

Um material (`#include "nova/material.glsl"`) implementa `material(inout Surface s)`; `s` já chega preenchido pelo `Material` (cor × textura, checker, metallic, roughness, emissive). O `forward.frag` da própria engine é exatamente essa interface com um `material()` vazio:

```glsl
#version 460
#include "nova/material.glsl"

void material(inout Surface s) {
    float scan = step(0.5, fract(s.worldPos.y * 8.0 - nova_time())); // worldPos: mundo módulo 4096 m
    s.albedo   = mix(s.albedo, s.custom.rgb, 0.6);
    s.emissive += s.custom.rgb * scan;            // também: s.normal, s.metallic, s.roughness, s.unlit
}
```

## Vertex shaders de material

Um **vertex shader de material** (`#include "nova/vertex.glsl"`, em `Material::vertexShader`) implementa `void vertex(inout NovaVertex v)` e move os vértices no espaço do objeto, depois do skinning: vento, ondas, balanço. Ele recebe `v.position`, `v.normal`, `v.uv` e `v.instance` (`nova_custom(v.instance)` dá os `customParams`, `nova_worldPosition` a posição no mundo e `nova_time()` o tempo). O `forward.vert` da engine é essa interface com um `vertex()` vazio. Os shadow maps do objeto usam o mesmo shader, então a sombra acompanha.

Limites:
- esses objetos ficam fora do culling de GPU e do prepass, porque os limites da malha deixam de valer;
- sombras e reflexos traçados veem a malha sem deformação;
- os vetores de movimento deslocam a posição do frame anterior pelo deslocamento deste.

Com `NOVA_WRAP_RENDER_MODES`, o renderer usa a variante `wrap` do shader, que o `nova_add_game_shaders` gera para cada `.vert`. Exemplo: [assets/shaders/wave.vert](../assets/shaders/wave.vert), uma bandeira ao vento (`Sandbox --wave`).

## Pós-processamento

Um efeito de pós (`#include "nova/postprocess.glsl"`) implementa `vec3 postProcess(vec2 uv)` usando `nova_scene(uv)`, `nova_params()`, `nova_texelSize()`, `nova_time()` e a **profundidade**: `nova_depth(uv)` (0..1, 1 = céu), `nova_linearDepth(uv)` (distância ao plano da câmera, em metros) e `nova_viewPosition(uv)`. Exemplos: [assets/shaders/hologram.frag](../assets/shaders/hologram.frag), [assets/shaders/vignette.frag](../assets/shaders/vignette.frag) e [assets/shaders/fog.frag](../assets/shaders/fog.frag) (neblina por distância; `Sandbox --fog`).

## Pré-compilar no CMake

```cmake
nova_add_game_shaders(MyGame
    MATERIALS assets/shaders/water.frag       # + variante ray query (water.frag.rq.spv)
    SHADERS   assets/shaders/vignette.frag assets/shaders/blur.comp
    DEPENDS   assets/shaders/noise.glsl)      # includes do jogo que devem disparar rebuild
```

## Detalhes

- Os headers `nova/*.glsl` vão para `<exe>/shaders/include`; `#include "x.glsl"` também resolve ao lado do arquivo que inclui.
- O renderer compila sozinho a **variante ray query** de cada material (`NOVA_RAY_QUERY`) na primeira vez que ela é usada; ela traz as sombras, os reflexos e o AO traçados. Sem ela (ou sem RT na GPU), o material é desenhado com shadow maps e a aproximação especular da luz ambiente.
- Um erro de compilação mantém o SPIR-V anterior e registra o erro (`ShaderLibrary::error`); se o *primeiro* compile falhar, o objeto usa o material padrão até o arquivo ser corrigido. Pipelines são recriados quando `version()` muda.
- Cache em `<exe>/shader_cache`, validado por hash do conteúdo da fonte e de cada include.
- Shaders são assets (`.vert`, `.frag`, `.comp`, `.rgen`, `.rmiss`, `.rchit`, `.rahit` e as formas `.glsl`/`.spv`; só fragment shaders entram como material): cenas guardam `Material::shader` por GUID. No editor: campo **Shader** no inspetor (combo ou arrastar do painel Assets), soltar o shader sobre um objeto no viewport, ações *Apply to Selection* / *Reload*, e o painel **Renderer** lista os shaders (origem, versão, erros) e os passes de pós.

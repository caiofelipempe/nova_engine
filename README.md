# Nova Engine

Engine 3D em C++20, distribuída como **biblioteca** (`Nova::Engine`). Usa Vulkan 1.3 e GLFW, ambos atrás de interfaces abstratas (backends), ECS com EnTT, Dear ImGui (docking), física Jolt determinística e um renderer híbrido. Com **ray tracing**, as sombras, os reflexos e o AO saem por ray query, e há um pipeline de RT com path tracer de referência. Sem RT, as sombras vêm de **shadow maps** (em cascata para o sol, de cubo para as point lights).

## Usando a engine no seu `main`

```cpp
#include <nova/Nova.h>

struct Spin : nova::Script {                       // lógica de gameplay por entidade
    void onUpdate(float dt) override { transform().rotateLocal(nova::Angle::fromRadians(dt), nova::UnitVec(0, 1, 0)); }
};

struct MyGame : nova::GameLayer {                  // já atualiza e renderiza a Scene
    void onStart() override {
        auto cam = scene().createEntity("Camera");
        cam.add<nova::CameraComponent>();
        cam.transform().position = {0, 2, 6};

        auto sun = scene().createEntity("Sun");
        sun.add<nova::DirectionalLightComponent>();
        sun.transform().rotation = nova::Quat::aroundX(nova::Angle::fromDegrees(-45));

        auto box = scene().createEntity("Box");
        box.add<nova::MeshComponent>(renderer().cube());
        box.addScript<Spin>();
    }
};

int main() { return nova::run<MyGame>({.name = "My Game", .width = 1280, .height = 720}); }
```

E no CMake do jogo:

```cmake
add_subdirectory(path/to/nova)          # ou a pasta deste repositório
nova_add_app(MyGame src/main.cpp)       # linka Nova::Engine e copia os shaders
```

O exemplo completo está em [sandbox/src/main.cpp](sandbox/src/main.cpp): uma bancada de testes de física (pilhas, materiais, formas, juntas, CCD, personagem, sensores e layers, bordas do mundo) com pausa, passo a passo, colliders e contatos visíveis e verificação de determinismo.

**Níveis de API** — use só o que precisar:

| Nível | O que você escreve | Para quê |
|---|---|---|
| `nova::run<GameLayer>()` | só `onStart` / `onTick` | jogos simples |
| `Application` + `Layer` | vários layers, `onUpdate`/`onImGui`/`onRender` | ferramentas, editor |
| `Renderer` + `RenderScene` | listas de desenho manuais, sem ECS | integrações próprias |
| `rhi::Device` / `CommandList` | passes e pipelines próprios | features novas de rendering |

## Guias

| Guia | Assunto |
|---|---|
| [docs/SCENES.md](docs/SCENES.md) | reflexão de componentes e scripts, cenas, prefabs e hierarquia |
| [docs/PHYSICS.md](docs/PHYSICS.md) | corpos, colliders, consultas, juntas, personagem, determinismo |
| [docs/ANIMATION.md](docs/ANIMATION.md) | clipes, mistura, máscaras, eventos e skinning |
| [docs/RENDERER.md](docs/RENDERER.md) | câmeras, materiais, render graph, sombras, efeitos e ray tracing |
| [docs/SHADERS.md](docs/SHADERS.md) | materiais, vertex shaders, pós-processamento e compute do jogo |
| [docs/WORLD_SPACE.md](docs/WORLD_SPACE.md) | posições inteiras, mundo circular, ponto fixo, tempo exato e streaming |
| [docs/EDITOR.md](docs/EDITOR.md) | montar o editor do jogo: painéis, comandos, ferramentas, hot reload |

## Build

Requisitos: Visual Studio 2022, CMake ≥ 3.25, Vulkan SDK (glslc), vcpkg com `VCPKG_ROOT` definido.

```powershell
cmake --preset windows-vs2022
cmake --build --preset debug      # ou release
build\bin\Debug\NovaEditor.exe
build\bin\Debug\Sandbox.exe       # bancada de testes de física
ctest --preset debug              # testes headless
doxygen docs/Doxyfile             # referência da API em build/docs/html (requer Doxygen)
```

Opções úteis do `Sandbox.exe`:

| Opção | O que faz |
|---|---|
| `--check` | confere o determinismo de todos os cenários e sai |
| `--scenario "nome"` | abre direto num cenário |
| `--frames N` | sai após N frames e grava no `nova.log` as estatísticas de render e os tempos de frame (média, mínimo, mediana, p99, máximo, frames irregulares) |
| `--screenshot arquivo.png` | com `--frames`, grava a imagem do último frame |
| `--paused` | começa com a simulação pausada |
| `--no-vsync` | não espera o monitor, para medir custo |
| `--size LxA` | tamanho da janela |

As que ligam e desligam efeitos de imagem estão nos guias do [renderer](docs/RENDERER.md) e do [mundo circular](docs/WORLD_SPACE.md#cenários).

### Opções de compilação

| Opção do CMake | Padrão | O que muda |
|---|---|---|
| `NOVA_SHARED` | `ON` | Engine e editor como DLLs, para o código do jogo ser uma DLL recarregada a quente. `OFF`: bibliotecas estáticas, sem hot reload |
| `NOVA_SHADER_COMPILER` | `ON` | Compila shaders do jogo em runtime (usa o `shaderc_combined` do Vulkan SDK). `OFF`: só SPIR-V pré-compilado (veja [Shaders do jogo](docs/SHADERS.md)) |
| `NOVA_WRAP_RENDER_MODES` | `ON` | `RenderSettings::wrapShift` e `wrapRepeat` escolhem como desenhar o que cruza a emenda do mundo circular. `OFF` (preset `windows-vs2022-nowrap`, em `build-nowrap/`): cada objeto aparece na cópia mais próxima da câmera. Veja [Renderização na emenda](docs/WORLD_SPACE.md#renderização-na-emenda-nova_wrap_render_modes) |
| `NOVA_TRIG_STD` | `ON` | Trigonometria pela biblioteca padrão do C++ em `float`, que não garante os mesmos bits entre plataformas. `OFF` (preset `windows-vs2022-inttrig`, em `build-inttrig/`): versão inteira da engine, mais precisa e com os mesmos bits em qualquer plataforma. **Lockstep e replays entre builds diferentes precisam de `OFF`** |

### Documentação da API e dependências

A API pública é documentada no estilo Doxygen nos headers de `engine/src/nova/`. Com o Doxygen instalado, o CMake também cria o target `NovaDocs`.

As dependências (manifest [vcpkg.json](vcpkg.json)) são instaladas automaticamente no configure: GLFW, Vulkan Memory Allocator, glm, EnTT, spdlog, Dear ImGui (docking), ImGuizmo, cgltf, stb (imagens: leitura e PNG das capturas), Jolt Physics, nlohmann-json, miniaudio. O Jolt vem de um *overlay port* ([cmake/vcpkg-ports/joltphysics](cmake/vcpkg-ports/joltphysics), ligado em [vcpkg-configuration.json](vcpkg-configuration.json)): a mesma versão, compilada com `CROSS_PLATFORM_DETERMINISTIC=ON`; o configure recusa um Jolt sem isso.

Em Debug, as validation layers do Vulkan ficam ligadas e as mensagens vão para o console e para `nova.log`.

### Integração contínua e formatação

O [CI](.github/workflows/ci.yml) roda no GitHub Actions a cada pull request e a cada push na `main`: compila e testa no Windows os presets `debug`, `release`, `nowrap-debug` e `inttrig-release`. O `Sandbox --check` precisa de GPU e continua sendo uma conferência local.

O estilo está no [.clang-format](.clang-format), feito para o clang-format 19. O CI confere só as linhas que o pull request muda. Para formatá-las antes de enviar:

```powershell
pip install clang-format==19.1.5  # uma vez; instala também o git clang-format
git clang-format main             # formata só o que mudou em relação à main
```

## Arquitetura

```
engine/src/nova/
  core/       Application (loop), Layer, Log (spdlog)
  math/       WorldSpace, GlobalPosition / GlobalOffset (posições inteiras exatas), TimePoint / Duration (tempo exato em flicks), rotações (quaternion + Euler em 6 ordens), unidades
  platform/   Window (interface) + Input        → glfw/  (backend GLFW)
  audio/      Audio (miniaudio), clipes, fontes e ouvinte
  rhi/        Device, CommandList (interfaces)  → vulkan/ (backend Vulkan)
  renderer/   Renderer, RenderView, Mesh (+ raycast CPU), DebugDraw, ShaderLibrary — só fala com o RHI
  scene/      Scene (EnTT), Entity, Components, Script, GameLayer, SceneSerializer (JSON)
  physics/    PhysicsWorld (interface)          → backend/jolt/ (backend Jolt)
  reflect/    reflexão de tipos (componentes, scripts, structs, enums)
  assets/     AssetDatabase (GUIDs em .meta, importadores), glTF (cgltf), imagens (stb_image)
  ui/         tema/fontes do ImGui
engine/shaders/  GLSL → SPIR-V em build-time (glslc); nova/*.glsl são headers públicos para shaders do jogo
editor/src/      Nova::Editor — framework de editor extensível (painéis, comandos, inspetores, plugins)
editor/app/      NovaEditor — editor da Nova montado sobre o framework (exemplo de editor de jogo)
editor/game/     NovaEditorGame — código do jogo de exemplo numa DLL recarregada a quente pelo editor
sandbox/         bancada de testes de física usando só a API pública
```

**Backends.** `platform::Window` e `rhi::Device` são interfaces criadas por fábricas (`Window::create(WindowBackend::Glfw)`, `Device::create(Backend::Vulkan)`). Cada backend vive na sua pasta e é ligado por opções do CMake (`NOVA_RHI_VULKAN`, `NOVA_PLATFORM_GLFW`). A janela não depende de nenhuma API gráfica (a ponte WSI do Vulkan é type-erased), então dá para adicionar SDL3 sem mexer nas camadas de cima. Um backend D3D12 exige mais (veja o modelo de binding abaixo).

**Modelo de binding (bindless).** Todos os backends seguem o mesmo contrato:
- buffers são acessados no shader por *device address* (64 bits, via push constants) — vértices são lidos por "vertex pulling";
- texturas ficam num array global de descritores (`Device::bindlessIndex`), e storage images em outro (`Device::storageIndex`);
- acceleration structures também são referenciadas por endereço.

Isso mapeia direto para Vulkan (BDA + descriptor indexing) e é o modelo de que o ray tracing precisa (o hit shader tem de enxergar a geometria de qualquer objeto). As texturas mapeariam para o D3D12 (SM 6.6 `ResourceDescriptorHeap`), mas os **buffers por endereço não**: o HLSL não tem ponteiros em shader. Um backend D3D12 exige antes trocar, nos shaders (`GL_EXT_buffer_reference`) e no RHI, os endereços por buffers indexados num heap de descritores.

**Recursos.** São handles geracionais (`BufferHandle`, `TextureHandle`, …): handles obsoletos são detectados em vez de apontarem para outro recurso. A destruição é adiada até a GPU terminar os frames em voo. O estado das texturas é rastreado e as barreiras (sync2) são emitidas automaticamente.

**Frame.** Relativo à câmera (a GPU só vê posições medidas a partir dela; veja [docs/WORLD_SPACE.md](docs/WORLD_SPACE.md)). Cada frame é um render graph (a sequência completa está em [Render graph](docs/RENDERER.md#render-graph)): céu e forward PBR em HDR (RGBA16F), refinamentos (SSAO, TAA), pós-processamento, bloom, tonemap (ACES), anti-aliasing e UI. Os dados por frame vêm de um alocador linear num buffer de upload por frame em voo.

## Input e players

**Player 0 é teclado + mouse; players 1, 2, … são os gamepads conectados** (Xbox, PlayStation, Switch e outros, via o banco de mapeamentos SDL embutido no GLFW). Declare ações e eixos uma vez e consulte por player — o mesmo código serve para todos:

```cpp
nova::Input::bindAction("Jump", {.keys = {nova::Key::Space}, .gamepadButtons = {nova::GamepadButton::A}});
nova::Input::bindAction("Fire", {.mouseButtons = {nova::MouseButton::Left}, .gamepadTriggers = {nova::GamepadAxis::RightTrigger}});
nova::Input::bindAxis("Move", {.up = nova::Key::W, .down = nova::Key::S, .left = nova::Key::A,
                               .right = nova::Key::D, .stick = nova::GamepadStick::Left});

for (nova::u32 p = 0; p < nova::Input::playerCount(); ++p) {
    if (nova::Input::isActionPressed("Jump", p)) { /* ... */ }
    glm::vec2 move = nova::Input::axis("Move", p);     // +Y = frente/cima
}
```

- Ações: `isActionDown / Pressed / Released`; eixos 2D combinam 4 teclas (diagonais normalizadas) e opcionalmente o mouse para o player 0, e um analógico ou o d-pad para gamepads.
- Analógicos com **zona morta radial** reescalada (padrão 0.15) e +Y = cima; gatilhos de 0 a 1 com zona morta própria.
- Consultas diretas por dispositivo continuam disponíveis (`isKeyPressed`, `isMouseButtonPressed`, `isGamepadButtonPressed`, `gamepadLeftStick`, `gamepadDpad`…); controles sem mapeamento (volantes, manches) via `Input::joystickState` (eixos, botões e hats crus); mapeamentos extras com `Input::addGamepadMappings`.
- Conexões e desconexões aparecem no log; no cenário Gamepads do Sandbox, cada gamepad conectado ganha uma bola controlável.
- **Olhar com o mouse:** `Input::setCursorCaptured(true)` esconde e trava o cursor. O movimento fica sem limite de tela e vem em contagens brutas do mouse, sem a aceleração do ponteiro do sistema; o salto que a plataforma faz ao reposicionar o cursor não conta como movimento. O editor e o Sandbox capturam enquanto o botão direito está pressionado e giram 0,0008 rad por contagem, perto do padrão dos jogos. Valores bem maiores fazem cada contagem andar vários pixels na tela, e a rotação fica espaçada em movimentos lentos. No editor, a opção é `EditorCamera::lookSensitivity`, também no painel Renderer.

## Editor extensível

O editor é uma biblioteca (`Nova::Editor`): cada jogo monta o **seu** editor registrando painéis, comandos (menu + atalho + paleta `Ctrl+Shift+P`) e inspetores de componentes — os painéis embutidos usam a mesma API e podem ser substituídos ou removidos.

```cpp
struct MyGameEditor : nova::editor::EditorApp {
    void onSetup(nova::editor::Registry& r) override {
        r.panel<WavesPanel>();
        r.component<Health>("Health", [](Health& h) { ImGui::DragFloat("HP", &h.current); });
        r.command("Tools/Spawn Wave", [](auto& ctx) { spawnWave(ctx.scene()); }, "Ctrl+W");
    }
};
int main() { return nova::editor::run<MyGameEditor>(); }
```

Código do jogo com **hot reload**: com `nova_add_game_module(MyGame ...)` e `NOVA_GAME_MODULE(MyGame)` o jogo vira uma DLL que o editor recompila (`Ctrl+B`) e troca sem fechar, mantendo a cena (veja o guia).

No CMake: `nova_add_editor(MyGameEditor editor/main.cpp ...)`. Guia com receitas: [docs/EDITOR.md](docs/EDITOR.md).

Recursos do editor: undo/redo automático para qualquer edição (incluindo ferramentas do jogo) com painel *History*; seleção múltipla (clique na viewport, Ctrl/Shift, hierarquia); ferramentas de viewport registráveis (gizmos Move/Rotate/Scale, exemplo de pincel); visualização de seleção, colliders, luzes e câmeras via `DebugDraw`; cenas em JSON com Play/Stop restaurando tudo; paleta de comandos; painel **Assets** (pasta `assets/`) com arrastar-e-soltar de modelos, prefabs e texturas para a viewport e importadores/ações registráveis pelo jogo.

## Áudio

Som com a [miniaudio](https://miniaud.io) (vcpkg), atrás de uma classe `Audio` que não expõe a biblioteca:
- `AudioClip`: o som já decodificado (WAV, MP3 e FLAC: `decodeAudioFile`). Arquivos de som em `assets/` são assets ("Sound"): arrastados para a cena viram uma entidade tocando em laço.
- `AudioSourceComponent` toca numa entidade (`clip` por referência, volume, pitch, laço, "tocar ao começar", espacial com distâncias mínima e máxima); `AudioListenerComponent` marca o ouvinte (sem ele, a câmera principal). Scripts: `scene.playSource(e)`, `stopSource`, `playSound(clip, posição)` para um som avulso num ponto do mundo e `playSound(clip)` para música e interface.
- Cada som é posicionado relativo ao ouvinte pela diferença das posições `int64` (exato longe da origem e através das emendas do mundo circular), e só então vira `float` para a saída.
- Sem dispositivo de áudio (ou com `Audio(true)`), a saída é silenciosa mas as vozes andam no tempo e terminam: testes e servidores funcionam igual. `Application::audio()` é a saída padrão de toda cena.
- No editor, o inspetor escolhe o som pelo nome. Exemplos: `assets/sounds/hum.wav` (o moinho da cena de demonstração zumbe no Play) e `chime.wav`; no sandbox, as batidas dos objetos (`FlashOnHit`) fazem um estalo no ponto do contato.

## Roadmap

Feito:
- **Mundo:** ponto fixo, circular, com `WorldOrigin` e [streaming por blocos](docs/WORLD_SPACE.md#streaming-por-blocos).
- **Física:** Jolt determinístico, juntas, personagem, consultas e camadas.
- **Renderer:** materiais completos do glTF, render graph, culling na GPU (frustum e oclusão), shadow maps, bloom, SSAO, exposição automática, FXAA e TAA.
- **Ray tracing:** sombras, reflexos e AO por ray query, pipeline de RT, path tracer de referência e shaders de RT do jogo.
- **Shaders do jogo:** materiais, vertex shaders, pós-processamento com profundidade, compute e RT.
- **Cena:** hierarquia de transforms, animação dos nós, skinning, mistura de clipes, máscaras e eventos.

A fazer:
- **Editor:** receitas para IA / servidor MCP.
- **Backend D3D12:** depende de trocar os endereços de GPU nos shaders (veja o modelo de binding em [Arquitetura](#arquitetura)).

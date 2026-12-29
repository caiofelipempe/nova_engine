# Espaço do mundo: posições globais em inteiros

> **Estado atual:** veja a seção
> [Posição em 64 bits, mundo sempre circular e WorldOrigin](#posição-em-64-bits-mundo-sempre-circular-e-worldorigin-feito).
> Resumo:
> - `GlobalPosition`/`GlobalOffset` são `int64` Q45.18.
> - O mundo é **sempre circular**, com um tamanho por eixo (`WorldSize`, padrão 16 384 m). Não há
>   mais barreiras.
> - A física roda em relação a um `WorldOrigin` em grade.
> - A renderização é relativa à câmera; a opção `NOVA_WRAP_RENDER_MODES` escolhe como desenhar o que
>   cruza a emenda.
>
> As seções de "Modelo" a "Fases" descrevem um modelo anterior (unidade e bordas configuráveis) e
> ficam como histórico. A de "Próxima reformulação" descreve as etapas 1–6 (ponto fixo, Jolt
> determinístico), que estão feitas. Os blocos de 4096 m da etapa 7 foram adiados: com posições
> `int64`, mundo circular e `WorldOrigin`, não foram necessários até agora.

Objetivo: mundos grandes sem perda de precisão, com escala ajustável e bordas que dão a volta ou
são barreiras.

## Modelo

- **`GlobalPosition`**: um ponto no mundo. Três `int64` em ponto fixo; a unidade (metros por passo
  inteiro) é do mundo, padrão `2^-32 m` (32.32: ~0,2 nm de resolução).
- **`GlobalOffset`**: deslocamento entre pontos, também `int64` na mesma unidade. Toda relação entre
  pontos é inteira e exata: `b - a`, `a + d`, `d1 + d2`, `d * n`, comparação de distâncias
  (quadrados em 128 bits). `a + (b - a) == b` sempre, bit a bit.
- **`WorldSpace`**: configuração do mundo — unidade e, por eixo, tamanho e borda:
  - **Barrier**: posições saturam nos limites (até 2^63 unidades por eixo, para toda diferença
    caber num `int64`);
  - **Wrap**: o eixo dá a volta (até 2^64 unidades; com o tamanho máximo a volta é o próprio overflow
    do inteiro). A diferença entre dois pontos é sempre o caminho mais curto, atravessando a emenda.
- **Metros só nas bordas**: `fromMeters(double)` / `toMeters() → double` para inicializar e exibir;
  deslocamentos convertem de/para `vec3` (`float`) para geometria local, física e GPU. Operações não
  exatas por natureza (`length`, `lerp`, rotação, escala) são feitas em `double` e voltam arredondadas
  para a grade, sem acumular erro.
- **Unidades métricas** (`nova/math/Units.h`): `LengthUnit` de nanômetro a megâmetro, `convertLength`,
  `readableUnit` (escolhe a unidade para exibir). A escala do mundo e o tamanho dos eixos podem ser
  dados em qualquer unidade (`setUnit(1, LengthUnit::Millimeter)`,
  `setAxis(0, 50, LengthUnit::Kilometer, WorldBoundary::Wrap)`), e posições/deslocamentos convertem
  direto (`fromUnits`, `toUnits`, `length(unit)`, `distance(a, b, unit)`), com uma única
  multiplicação a partir dos passos inteiros.
- Vértices, offsets de colliders, rotação, escala e velocidades continuam `float`: são locais e pequenos.

```cpp
nova::WorldSpace::setActive(nova::WorldSpace(nova::WorldSpaceDesc{}
    .setUnit(1, nova::LengthUnit::Millimeter)                                   // passo de 1 mm
    .setAxis(0, 50, nova::LengthUnit::Kilometer, nova::WorldBoundary::Wrap)     // X dá a volta em 50 km
    .setAxis(1, 4, nova::LengthUnit::Kilometer, nova::WorldBoundary::Barrier)   // Y: barreira de 4 km
    .setAxis(2, 50, nova::LengthUnit::Kilometer, nova::WorldBoundary::Wrap)));

auto base = nova::GlobalPosition::fromUnits({12.5, 0, -3}, nova::LengthUnit::Kilometer);
base += velocity * dt;                                       // float em metros → passo inteiro exato
nova::GlobalOffset d = enemy - base;                         // exato, pelo caminho mais curto
double km = d.length(nova::LengthUnit::Kilometer);
```

**Tamanho máximo por dimensão.** Para dizer só "quero no máximo 10 km por dimensão" e deixar a
engine escolher a escala, use `WorldSpaceDesc::withMaxSize(10, LengthUnit::Kilometer)`: todos os
eixos ficam com 10 km e a unidade vira a mais fina que cabe (10 km / 2^63 ≈ 1,1 fm com barreira;
com `WorldBoundary::Wrap`, 10 km / 2^64). Com tamanhos diferentes por eixo, configure-os com
`setAxis` e chame `fitUnit()`: a unidade passa a caber no maior eixo.

```cpp
scene.setWorldSpace(nova::WorldSpaceDesc::withMaxSize(10, nova::LengthUnit::Kilometer));
```

## Na cena (fase 2)

- `TransformComponent::position` é um `GlobalPosition`. Atribuir metros continua natural
  (`t.position = {0, 3, 10}`), mover usa deslocamentos (`t.position += velocity * dt`), e
  `t.position - other.position` é um `GlobalOffset` exato. Para mexer num eixo só, guarde uma base e
  some um deslocamento (`position = base + glm::vec3(0, y, 0)`).
- `Scene::setWorldSpace(desc)` define o mundo da cena (as posições existentes são convertidas em
  metros); `Scene::update` reativa o mundo da cena a cada frame.
- Arquivos de cena gravam `"world": {"unit", "axes": [{"size", "boundary"}]}`. Posições são gravadas
  como `[x, y, z]` em metros quando a conversão é exata (o caso comum, e o formato antigo — cenas
  antigas carregam sem mudança); senão como `{"raw": [inteiros], "meters": [...]}`, exato.
- Prefabs guardam deslocamentos exatos a partir da primeira entidade e são instanciados em qualquer
  `GlobalPosition`.
- `TransformComponent::matrixRelativeTo(origem)` dá a matriz com a translação medida a partir de um
  ponto próximo (a câmera, na fase 3). `matrix()` ainda é absoluta em `float`.
- Inspetor: posição em metros com `double` (o tooltip mostra a unidade legível e os passos inteiros);
  editar um eixo move só ele, os outros continuam bit a bit.
- A física usa uma origem flutuante (fase 4).

## Renderização relativa à câmera (fase 3)

- `CameraData` tem uma `origin` (`GlobalPosition`); `CameraData::relative(eye, orientação, ...)` e
  `relativeLookAt(eye, direção, ...)` fazem do olho a origem. Tudo na `RenderScene` (transforms dos
  draws, luzes, TLAS) é medido a partir dela, então a GPU só vê `float` pequenos — testado com a
  cena inteira a 10.000 km da origem, onde o `float` absoluto tem precisão de 1 m.
- `Scene::buildRenderScene` monta tudo relativo à câmera (`TransformComponent::matrixRelativeTo`).
- Shaders: posições são relativas à câmera (`s.relativePos`, exato, é o que a iluminação usa);
  `s.worldPos` é a posição de mundo **módulo 4096 m** (`NOVA_WORLD_TILE`), contínua para padrões
  cujo período divide 4096 m (o checker, ruído em potências de 2) e precisa em qualquer lugar.
  `FrameData::originTiled` leva a origem já reduzida (em inteiro, quando a unidade permite).
- `DebugDraw` recebe `GlobalPosition` (metros em `vec3` convertem implicitamente) e guarda as linhas
  relativas a uma origem própria (a câmera do frame anterior); o renderer corrige a diferença para a
  câmera atual com um único deslocamento por render.
- Editor: a câmera é uma `GlobalPosition`; o raio do mouse (`ViewportState::rayOrigin`), o picking
  (`PickHit::point`), o ponto de spawn e o soltar de assets são exatos; o gizmo trabalha em espaço
  da câmera e só regrava a posição quando ela de fato mudou.

## Física com origem flutuante (fase 4)

- O Jolt continua em `float`, mas em torno de `Scene::physicsOrigin()`, uma `GlobalPosition`:
  corpos entram como `posição − origem` e voltam como `origem + p`.
- A origem segue um foco: `Scene::setPhysicsFocus(p)` (ex.: o jogador) ou, sem foco, a câmera
  principal. Quando o foco passa de `physicsRebaseDistance` (1024 m) da origem, todos os corpos são
  deslocados de uma vez (`PhysicsWorld::shiftOrigin`), mantendo velocidades e sono. O deslocamento é
  um valor que o `float` representa exatamente, então origem inteira e Jolt nunca divergem.
- A precisão é a do `float` em torno do foco: ~0,06 mm a 1 km, ~0,5 mm a 5 km. Corpos longe do foco
  (ex.: outro jogador a dezenas de km) ficam menos precisos — várias regiões de física são a fase 6.
- Consultas (`raycast`, `sweep*`) recebem `GlobalPosition` (metros convertem implicitamente) e
  `SceneHit::point` / `sweptPoint` e `Collision::point` / `otherPoint` são `GlobalPosition`.
- **Barreiras:** bordas de eixos `Barrier` a menos de `barrierWallRange` (8 km) da origem viram
  paredes estáticas no Jolt (sem restituição própria), recriadas a cada rebase. Encostar nelas chama
  `Script::onWorldBoundary(WorldBoundaryHit{axis, side, point, normal})`; raycasts acertam a parede
  com `entity` inválida. Movimentos sem física (scripts, kinematic) saturam na borda pela própria
  aritmética de `GlobalPosition`.
- **Volta (Wrap):** como as posições relativas usam o caminho mais curto, corpos dos dois lados da
  emenda são vizinhos para o Jolt quando o foco está perto dela, e um corpo que atravessa a emenda
  reaparece do outro lado.
- Testado com a cena física inteira a 10.000 km da origem (pilha de caixas estável, consultas
  corretas), onde o Jolt em coordenadas absolutas teria precisão de 1 m.

## Editor (fase 5)

- Painel **World**: passo (unidade) e, por eixo, tamanho e borda, cada valor na unidade métrica que
  for mais cômoda; "Finest step for these sizes" (`fitUnit`) e "Every axis at most this"
  (o `withMaxSize`); prévia do resultado já com os limites aplicados; Apply / Revert. Mostra também a
  posição da câmera e, durante o Play, a origem da física. Fica bloqueado durante o Play.
- `EditorContext::setWorldSpace(desc)` aplica como **um passo de undo**: entidades e a câmera do editor
  mantêm o lugar em metros; o undo volta as configurações e cada posição bit a bit.
- *View/Show World Bounds* (ligado por padrão): bordas `Barrier` em vermelho e emendas `Wrap` em
  ciano, como uma grade ancorada no mundo, quando estão a menos de 300 m da câmera.
- A câmera do editor atravessa a emenda sem pulo, e renderização, picking e gizmo veem o mundo
  contínuo através dela (coberto pelos testes do editor).
- A posição da câmera aparece no canto da viewport, na unidade mais legível.

## Regiões de física e determinismo (fase 6)

- **Focos:** `scene.setPhysicsFoci({p1, p2, ...})` (ex.: um por jogador); sem focos, a câmera principal.
- **Regiões:** focos a menos de `2 × physicsRegionRadius` (padrão 4 km) formam uma região — um mundo
  Jolt próprio com origem flutuante no **centróide** dos seus focos. Focos distantes viram regiões
  separadas, cada uma precisa em volta dos seus jogadores; quando eles se aproximam, as regiões se
  fundem (e se separam de novo ao se afastarem).
- **Corpos:** um corpo dinâmico/kinematic pertence à região do foco mais próximo, se estiver a menos
  de `physicsRegionRadius` (+ o tamanho do collider); fora disso fica **dormente** — congelado, sem
  corpo no Jolt, com a velocidade guardada (`setLinearVelocity`/`addImpulse` num corpo dormente
  atualizam essa velocidade) — e volta a simular, com a mesma velocidade, quando um foco se aproxima.
  Corpos estáticos entram em todas as regiões que alcançam. `scene.isPhysicsDormant(e)`.
- `physicsRegionRadius = 0` → alcance ilimitado: uma região só com tudo (o comportamento da fase 4).
- Consultas vão para a região em volta da origem da consulta; `physicsRegionCount()`,
  `physicsOrigin(i)`, `physicsBodyCount()`. O painel World mostra as regiões e edita a distância de
  simulação; o painel Renderer conta corpos e regiões.
- **Determinismo:** mesmo build + mesma cena + mesmas entradas → mesmo resultado, bit a bit,
  passo a passo (inclusive com rebases e troca de região: tudo é decidido em ordem determinística, a
  aritmética de posição/tempo é inteira e o Jolt é determinístico mesmo com várias threads).
  `scene.stateHash()` resume posições exatas, rotações, escalas e velocidades em ordem de UUID — para
  detectar dessincronização em lockstep ou validar replays.
- **Entre plataformas/compiladores** o Jolt precisa ser compilado com `CROSS_PLATFORM_DETERMINISTIC=ON`
  (o port do vcpkg fixa `OFF`; um overlay port resolve, com algum custo de desempenho). A parte da
  engine já é inteira/IEEE estrita; não há `fast-math`.

## Renderização circular (mundos que dão a volta): plano original, depois feito (veja Renderização na emenda)

> Feito em boa parte, com a opção `NOVA_WRAP_RENDER_MODES` (`wrapShift`, `wrapRepeat`): veja
> [Renderização na emenda](#renderização-na-emenda-nova_wrap_render_modes). Texto original abaixo.

Hoje a física é circular, mas a renderização desenha cada objeto **uma vez**, na cópia mais próxima
da câmera. Basta enquanto o alcance da visão (`farClip`) for menor que meia volta; num mundo de 60 m
vendo a 400 m, o mundo deveria se repetir até o horizonte — e só aparece uma volta.

Plano:
- **Opcional, sem custo quando não precisa:** uma configuração (ex.: `RenderSettings::wrapCopies`
  = `Off` / `Auto` / `On`, padrão `Off`). Desligada, o caminho atual não muda (nenhum teste de
  cópia). Em `Auto`, as cópias só são consideradas quando o mundo tem eixo com volta **e** o alcance
  da câmera passa de meia volta desse eixo — num mundo grande isso nunca acontece, então nada extra
  roda. A decisão é feita uma vez por frame (por câmera), não por objeto.
- **Cópias por volta:** para cada eixo com volta, gerar as cópias de cada objeto deslocadas de
  `k × tamanho do eixo`, para todo `k` cuja cópia caia dentro do alcance da câmera
  (`|k| ≤ ceil(farClip / tamanho)`); combinar os eixos (X × Z). Cópias em lugares diferentes não são
  duplicatas: um objeto atravessando a emenda deve mesmo aparecer duas vezes, uma de cada lado.
- **Estabilidade:** testar todas as cópias no alcance (não só a "mais próxima") — senão um objeto a
  meia volta pula de lado entre frames.
- **Culling por cópia:** frustum culling de cada cópia contra a câmera (bounds da malha × transform),
  para o custo crescer só com o que aparece; limite de cópias por objeto e por frame.
- **Desenho por instâncias:** as cópias de uma malha viram instâncias extras no mesmo draw (o
  `InstanceData` já é por instância), sem novos objetos no ECS.
- **O resto do frame:** luzes pontuais também replicadas; TLAS (sombras por ray tracing) com as
  cópias, senão objetos do outro lado da emenda não projetam sombra; DebugDraw e picking cientes das
  cópias (clicar numa cópia seleciona o objeto original).
- **Física:** a janela `float` já cobre uma volta em torno do foco; colisões **entre** cópias
  (um corpo encostando na própria cópia em mundos menores que ele) ficam como caso-limite documentado.
- Testes: um mundo pequeno com `farClip` maior que várias voltas deve desenhar as cópias certas, sem
  saltos ao mover a câmera e sem cópias fora do campo de visão.

## Cenários de teste: mundo pequeno com bordas fechadas e abertas

> Histórico: o mundo com barreiras saiu. Os cenários atuais estão em
> [Cenários](#cenários).

No editor, menu **Game/Scenarios**:
- **Small World: Closed Edges** — 60 × 40 × 60 m com barreira em todos os eixos. Bolas andam e
  são chutadas em direções novas; ao tocar uma borda elas piscam (`onWorldBoundary`) e quicam como
  bilhar. A grade vermelha mostra as barreiras; a câmera do editor para na borda.
- **Small World: Open Edges (wrap)** — X e Z dão a volta a cada 60 m (Y é barreira de 40 m). O
  chão são 6 × 6 ladrilhos, sempre desenhados e simulados pelo caminho mais curto, então ele te
  cerca mesmo na emenda; bolas rolam para sempre atravessando as emendas; pilares marcam os dois
  lados da emenda X (vermelho em +27 m, azul em −27 m) e a emenda Z (amarelo). A câmera começa
  olhando para a emenda X: voe por ela (RMB + WASD) e o mundo continua.

Aperte **Play** (F5) para a física; o painel **World** mostra as configurações e a origem da
física. O código é `editor/game/WorldScenarios.cpp`; os mesmos cenários rodam sem tela em
`tests/ScenarioTests.cpp` (nada sai do mundo fechado e as bordas são tocadas; no aberto, toda bola
dá mais de duas voltas sem cair do chão).

Correção que estes cenários revelaram: num mundo que dá a volta em menos que a distância de rebase,
a janela `float` da física não acompanhava os corpos — uma bola que atravessava a emenda caía pelo
chão. Agora, em mundos com volta, o rebase acompanha os focos a cada 1/8 do menor eixo com volta e,
a cada atualização, corpos a mais de meia volta da origem são recolocados no ponto equivalente pelo
caminho curto (velocidade mantida).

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
  exato, sem deriva); `Application::frameDuration()` mede o frame direto do relógio do sistema; o
  `dt` dos scripts continua `float` em segundos. Shaders recebem `nova_time()` dentro de um ciclo de
  1 hora (`Scene::kShaderTimeCycle`, módulo inteiro), então o `float` nunca perde precisão.

Vetores e quaternions continuam sendo os do glm (genérico por tipo em tempo de compilação:
`glm::vec3`, `glm::dvec3`, `glm::i64vec3`...). `GlobalPosition::raw()` e `GlobalOffset::raw()`
devolvem os passos como `glm::i64vec3`.

Status: **Fases 1 a 6 concluídas.** (`engine/src/nova/math/`, testes em `tests/WorldSpaceTests.cpp`).

## Fases

1. **Tipos e aritmética** — `WorldSpace`, `GlobalPosition`, `GlobalOffset`, `UInt128`, conversões,
   helpers (`lerp`, `moveTowards`, `rotateAround`), testes headless. Nada do resto da engine muda.
2. **Cena** — `TransformComponent::position` vira `GlobalPosition`; a cena guarda o `WorldSpace`
   (serializado); reflexão/serialização do novo tipo (JSON exato em inteiros + metros legíveis);
   inspetor e gizmo em metros; migração de cenas antigas (`vec3`) e de todo o código existente.
3. **Renderização relativa à câmera** — `buildRenderScene` converte cada transform para
   `objeto − câmera` em `float`; a câmera fica na origem para a GPU; TLAS idem; DebugDraw e picking
   recebem posições globais.
4. **Física com origem flutuante** — o Jolt continua em `float`, numa origem local inteira que segue um
   foco (câmera/jogador) e é rebaseada ao se afastar; consultas e eventos de contato usam
   `GlobalPosition`; planos estáticos de colisão nas barreiras próximas; evento
   `Script::onWorldBoundary`.
5. **Editor** — painel de configurações do mundo, desenho das barreiras e emendas, câmera do editor
   atravessando a emenda sem pulo.
6. **Regiões de física e determinismo** — vários focos (jogadores distantes), cada grupo com seu
   mundo físico; corpos dormentes fora do alcance; hash de estado para lockstep/replay.
7. **Futuro: backend de física com posições inteiras nativas** — para um motor de física próprio
   em ponto fixo:
   - capacidade declarada pelo backend (ex.: `caps().globalPositions`);
   - variante inteira do contrato do `PhysicsWorld`: criação de corpos, transforms, consultas e
     eventos de contato em `GlobalPosition`/`GlobalOffset`, e `step(Duration)` em vez de `f32`;
   - na cena, com um backend inteiro: uma região só, origem zero, sem rebase e sem `float` no
     caminho (determinismo entre plataformas); com o Jolt, o caminho atual continua igual;
   - um backend esqueleto que passe nos testes de interface, para o motor próprio nascer encaixado.
   Do lado do motor: matemática de ponto fixo para rotações/quaternions, raiz e trigonometria
   determinísticas, colisão (GJK/EPA ou formas analíticas) e solver — velocidades e rotações
   podem ser ponto fixo de 32 bits; posições usam os 64 bits de `GlobalPosition`.

   **Diretriz de desenho: corpo global, forma local.**
   - Posição do corpo em `GlobalPosition` (`int64`); forma e vértices (poliedros, malhas de colisão,
     offsets) em coordenadas **locais ao corpo** de 32 bits — `float`, ou ponto fixo 16.16
     (±32 km com 15 µm de precisão) para um motor inteiro determinístico. A unidade do mundo
     (2⁻³² m) não serve para o local: em 32 bits ela cobriria só ±0,5 m.
   - Fase ampla em inteiro (AABBs em `int64` ou por célula); para cada par próximo,
     `posB − posA` exato em `int64` vira um deslocamento pequeno, e a colisão estreita (GJK/EPA,
     SAT) e o solver rodam num **referencial local ao par**, ancorado num dos corpos — o mesmo
     princípio da renderização relativa à câmera.
   - Corpos gigantes (terrenos de km) são fatiados em pedaços, cada um com origem global própria e
     vértices locais pequenos.
   - `int64` em tudo não ajuda: a precisão necessária é relativa ao tamanho do corpo, e vértices em
     `int64` dobram memória e banda e tornam a rotação (produtos de 128 bits, metade da largura
     SIMD) várias vezes mais lenta.

   **Contrato global (feito):** a engine fala com a física só em posições globais.
   - `physics::PhysicsWorld` é o contrato da engine: `BodyDesc::position` é `GlobalPosition`,
     a forma (`ShapeDesc`) é local ao corpo, consultas e contatos devolvem `GlobalPosition`,
     `moveKinematic`/`step` recebem `Duration`; `setFocus(SimulationFocus)` passa focos, alcance,
     distância de rebase e alcance das paredes como dicas; barreiras chegam como
     `kWorldBoundaryUserData`.
   - `physics::local::World` é o contrato `float` relativo a uma origem — o que o Jolt
     (`JoltPhysicsWorld`) implementa. Só o backend o vê (não está em `Nova.h`).
   - `physics::FloatingOriginWorld` implementa o contrato global sobre mundos `local`: regiões,
     rebase, corpos dormentes, troca de região e paredes saíram da `Scene` e vivem aqui. É o único
     lugar onde posições globais viram `float`. `PhysicsWorld::create(Backend::Jolt)` devolve o Jolt
     envolvido nele.
   - Um motor que trabalhe em inteiros implementa `PhysicsWorld` direto e entra com
     `scene.startSimulation(makeScope<MeuMundo>())` — testado com um backend inteiro mínimo a
     10.000 km da origem (posições exatas na ida e na volta, sem origem flutuante).
   - Tipos glm: `GlobalPosition` guarda `glm::i64vec3`; `GlobalOffset` *é* um `glm::i64vec3`
     (operadores exatos/saturados próprios); formas e vértices locais são `glm::vec3`; um motor
     inteiro usaria `glm::i32vec3` em 16.16 para o local.

   **Estado atual da estrutura em relação a essa diretriz:**
   - Já segue: posição da entidade é `GlobalPosition`; colliders (`halfExtents`, `radius`,
     `offset`) são locais em `float`; vértices de malha (renderização) são locais ao objeto.
   - Já segue também: o contrato da engine é global (acima); a conversão para `float` ficou
     confinada ao adaptador do Jolt.
   - Ainda não segue: dentro do Jolt, fase ampla e colisão rodam em `float` no espaço da região
     (preciso até alguns km, não determinístico entre plataformas) — é a natureza do Jolt; não há
     fatiamento de corpos grandes nem tipo local em ponto fixo.
   - Formas (feito): Cylinder, **ConvexHull** e **Mesh** com vértices locais em `ShapeGeometry`,
     compartilhada por ponteiro (corpos e regiões não copiam a malha; o Jolt guarda as formas
     construídas em cache). Poliedros entram no contrato como **pontos**, não como faces: o Jolt
     constrói a própria envoltória (faces, planos) e descartaria faces dadas; um motor próprio deve
     derivar dos pontos a estrutura que a colisão dele usa (half-edge com planos de face via
     quickhull, para SAT e recorte de contatos; o GJK só precisa dos vértices).
   - O que falta para o motor próprio: o próprio motor (envoltória/half-edge, colisão por par em
     referencial local, solver em ponto fixo).

## Reformulação: ponto fixo e mundo de 16 km (etapas 1–6 feitas; blocos adiados)

Ainda não implementado. Substitui o modelo atual (posição `int64` com unidade configurável, origem
flutuante, regiões e dormência) por um mais simples e determinístico.

### Motivação
- **Determinismo:** estado do mundo inteiro em ponto fixo, com soma exata e volta exata, sem depender
  da ordem das operações em `float`. A física usa o Jolt compilado com `CROSS_PLATFORM_DETERMINISTIC`:
  mesmo resultado bit a bit entre plataformas, com custo de cerca de 8%.
- **Simplicidade:** o mundo cabe na faixa em que o `float32` do Jolt é preciso, então a física recebe
  as posições direto, sem origem flutuante.
- **Sem 128 bits:** diferenças cabem em `i32`, quadrados em `i64`, e a soma dos três em `u64`
  (3 · 2⁶² < 2⁶⁴).

### O mundo: toro de 16 km
- A posição é `i32` em **Q13.18** (passo 2⁻¹⁸ m ≈ 3,8 µm, ±8.192 m).
- O mundo é **sempre circular**: a volta é o próprio estouro do `int32`, um toro de 16.384 m por eixo.
  Sem barreiras e sem tamanho ou unidade configuráveis.
- A conta é feita em `uint32` e convertida, porque estouro de inteiro com sinal é comportamento
  indefinido em C++. A diferença pelo caminho mais curto sai sozinha: `int32(a − b)`.
- Na física, fica só uma camada fina para a emenda do toro: a janela de uma volta acompanha o foco, e
  os corpos são levados para a volta mais próxima dele.

### Tipos e pontos (lib `fpm`, `fpm::fixed<int32_t, int64_t, F>`)
O ponto de cada tipo foi escolhido para cobrir a menor variação que o Jolt 5.5 resolve:
- tolerância de colisão: 0,1 mm;
- manifold: 1 mm;
- limiar de sono: 0,03 m/s, que a 60 Hz dá 0,5 mm por passo;
- restituição: só a partir de 1 m/s.

**Regra:** o passo de cada tipo produz, em 1/60 s, uma variação de no máximo 3,8 µm, abaixo de 1/25
da tolerância de colisão. Por exemplo, para a força: 4 mN em 1 kg por (1/60 s)² dá 1,1 µm.

| Atributo | Tipo | Passo | Faixa |
|---|---|---|---|
| Posição, tamanhos, offsets, âncoras | Q13.18 | 3,8 µm | ±8.192 m (volta de 16.384 m) |
| Velocidade, aceleração, gravidade, velocidade angular | Q15.16 | 15 µm/s · 1,5×10⁻⁵ rad/s | ±32.768 |
| Ângulos | Q3.28 | 3,7×10⁻⁹ rad | ±8 rad |
| Quaternion | Q1.30 | 9,3×10⁻¹⁰ | ±2 |
| Escala, coeficientes, massa | Q15.16 | 1,5×10⁻⁵ | ±32.768 |
| Força, impulso, torque | Q23.8 | 4 mN | ±8,4 MN |
| Posição global no modo grande | `i64` Q45.18 | 3,8 µm | ±3,5×10¹³ m |
| Tempo | `Duration` (flicks em `i64`, como hoje) | — | — |

Entram em ponto fixo os atributos de **simulação**:
- transform: posição, rotação, escala;
- componentes de física, joints e personagem;
- gravidade;
- a API de física e de scripts.

O rendering (câmera, luzes, materiais) continua em `float`. A conversão acontece só nas fronteiras:
Jolt, renderer e ImGui.

### O que sai
- `math/Integer.h` (`UInt128` e as operações saturadas). O `Duration` ganha as suas próprias
  operações saturadas em `i64`.
- `FloatingOriginWorld`, com as regiões, o rebase, a dormência e as paredes nas barreiras.
- Os ajustes de cena que dependiam disso: `physicsRegionRadius`, `physicsRebaseDistance`,
  `barrierWallRange`, `isPhysicsDormant`, `physicsOrigin`, `physicsRegionCount`.
- Unidade e tamanhos configuráveis do mundo, e a borda `Barrier`.
- Os cenários Small World de 60 m deixam de existir como mundos próprios. Os testes passam a ficar
  dentro de ±8 km.

### O que muda
- **`GlobalPosition`/`WorldSpace`:** `i32` Q13.18, com a volta pelo estouro.
- **Reflexão:** `FieldKind::Fixed`, `FixedVec3` e `FixedQuat`, com os `fracBits` no `FieldInfo`.
- **Serialização:** em metros, com `raw` em `i32` quando a conversão não for exata. Arquivos antigos
  com `raw` em `i64` são lidos pelos metros.
- **Editor:** o painel World só mostra o toro, e os widgets de ponto fixo convertem para `float` só
  para exibir.
- **Renderer:** o `tiledOrigin` e o `kWorldTile` são ajustados à volta de 16 km.
- **Física:** `PhysicsWorld::create` devolve um adaptador direto sobre o Jolt (local = global, em
  metros). O contrato frontend/backend é mantido, para o adaptador de blocos do modo grande entrar no
  mesmo lugar.
- **Scripts:** `onUpdate(Duration)`, mantendo o atalho em `float`.

### Mundo grande por blocos (opção de compilação `NOVA_LARGE_WORLDS`)
Para um mundo contínuo maior que 16 km, sem tela de carregamento.

- **Posição global** em `i64` **Q45.18**, com a mesma fração. Mundos que cabem em ±8 km têm os mesmos
  valores brutos nos dois modos, então os arquivos são compatíveis.
- **Blocos de 4096 m** (2³⁰ passos). A física roda numa **janela 3×3** em volta do foco, em
  coordenadas `i32` locais ao bloco do meio. Isso garante pelo menos um bloco inteiro simulado em
  volta do jogador e cabe em ±6.144 m.
- **Recentrar é exato:** a origem anda um bloco, uma potência de 2, então o deslocamento é exato em
  inteiro e em `float`. O bloco do meio só troca quando o foco passa da divisa por 1/8 de bloco.
  Corpos fora da janela ficam dormentes, com o estado guardado.
- **Streaming com histerese:**
  - carrega o que entra no **5×5**;
  - descarrega só o que sai do **7×7**, depois de N segundos fora (ou por LRU, com orçamento de
    memória);
  - fila de carregamento por prioridade (o mais perto primeiro), com cancelamento do que deixou de
    ser necessário.

  Andar de um lado para o outro numa divisa não carrega nem descarrega nada.
- **Divisão de responsabilidades:** o mecanismo (janela, recentrar, dormência, fila, eventos
  `onChunkLoad`/`onChunkUnload`) fica na engine, porque precisa manter física, renderização e consultas
  consistentes. O **conteúdo** de cada bloco (entidades, terreno, de onde vem) é do jogo.

### Bordas do mundo (substituído)
As bordas `Wrap`/`Barrier` recortadas do toro saíram: veja
[Posição em 64 bits, mundo sempre circular e WorldOrigin](#posição-em-64-bits-mundo-sempre-circular-e-worldorigin-feito).

### Etapas de implementação
1. ✅ Ponto fixo: `fpm` via `FetchContent`, `math/Fixed.h` (aliases, `FixedVec3`, `FixedQuat`), testes de
   exatidão e de limites (`tests/FixedTests.cpp`).
2. ✅ Fim do `Integer.h` (o `Duration` tem as suas próprias operações saturadas).
3. ✅ Posição Q13.18 circular: `GlobalPosition`, `WorldSpace`, serialização (só metros, que são exatos),
   painel World (informativo), emendas no editor, renderer, cenários (arena com paredes e a emenda do
   toro) e testes.
4. ✅ Física direta no Jolt, saindo o `FloatingOriginWorld`: `physics/backend/TorusWorld` (um mundo Jolt,
   janela que segue o foco, volta mais próxima, juntas ao mundo recolocadas), contrato com
   `setFocus(GlobalPosition)` e `origin()`, sem regiões, dormência nem `onWorldBoundary`.
5. ✅ Atributos de simulação em ponto fixo, com reflexão, serialização, widgets e as APIs de física e de
   scripts:
   - `Fixed<F>` virou uma classe fina sobre `fpm::fixed` (zero por padrão, números entram implicitamente
     e arredondados, contas e comparações com números, formatos que não se misturam, `float` só
     explícito);
   - transform (rotação `FixedQuat`, escala `ScalarVec`), componentes de física, juntas, personagem e
     `PhysicsSettings::gravity`; `Scene::addForce`/`addImpulse` em `ForceVec`, `setLinearVelocity`/
     `linearVelocity` em `SpeedVec`; `rotate`/`rotateLocal` em ponto fixo (seno e cosseno do `fpm`);
   - reflexão `FieldKind::Fixed`/`FixedVec3`/`FixedQuat` com `fracBits` e acesso ao valor bruto;
     arquivos com o decimal mais curto que volta aos mesmos bits; widgets que só gravam o que foi
     editado;
   - `Script::onUpdate(Duration)`, com `onUpdate(float)` como atalho;
   - a conversão para `float` fica no `ScenePhysics.cpp` (o contrato `physics::PhysicsWorld` continua
     em `float` fora das posições: é a fronteira com o motor), no renderer e no ImGui. As consultas
     (raycast, sweep, overlap) recebem direções e distâncias em `float`: não são estado.
6. ✅ Jolt determinístico: overlay port do vcpkg (`cmake/vcpkg-ports/joltphysics`, a mesma 5.5.0, ligado
   em `vcpkg-configuration.json`) com `CROSS_PLATFORM_DETERMINISTIC=ON`; o CMake recusa um Jolt sem
   `JPH_CROSS_PLATFORM_DETERMINISTIC`. O teste `physics` confere um hash de estado de referência,
   gravado e igual em Debug e Release (MSVC x64); outra plataforma tem de chegar ao mesmo valor.
7. ✅ Modo grande: as posições são `int64` Q45.18, a física segue um `WorldOrigin` (seção abaixo) e o
   mundo carrega e simula por blocos em volta do foco (seção "Streaming por blocos"), sem flag de
   compilação.

## Posição em 64 bits, mundo sempre circular e WorldOrigin (feito)

Substitui o toro fixo de 16 km (a volta pelo estouro do `int32`) e as bordas `Barrier`.

### Posições
- `GlobalPosition`/`GlobalOffset` são três `int64` em **Q45.18**. O passo continua 2⁻¹⁸ m (≈ 3,8 µm),
  então posições dentro de ±8 km têm os mesmos bits de antes: arquivos e `stateHash()` não mudam.
- Os arquivos gravam metros. Acima de 2⁵³ passos por eixo (3,4×10¹⁰ m), em que o `double` deixa de
  ser exato, gravam também `{"steps": [...]}`, que é exato.
- `lengthSquared()` é exato até 2³¹ passos por eixo (8 km) e satura além disso. `compareLength`,
  `isShorterThan` e `isWithin` caem para `double` nesses casos, sem aritmética de 128 bits.

### O mundo é sempre circular
- `WorldSize` (`math/WorldSpace.h`) guarda o tamanho de cada eixo, em passos pares. O padrão é
  16 384 m (2³² passos) e a faixa vai de 1 m a 2⁴⁰ m. Todo eixo dá a volta.
- Um tamanho fica **ativo** de cada vez (`WorldSize::active()`, `ScopedWorldSize`). A aritmética de
  `GlobalPosition` dá a volta nele:
  - as coordenadas ficam sempre em [−L/2, L/2);
  - `b − a` é o caminho mais curto e `a + (b − a) == b`, bit a bit;
  - `lerp`, `distance` e o resto do código seguem certos perto da emenda sem cuidado especial.
- A cena ativa o seu tamanho (`update`, `buildRenderScene`, a simulação). `Scene::setWorldSize`
  leva toda posição para dentro do mundo novo. `Scene::activateWorld()` serve para quem mexe em
  posições de uma cena que não foi a última atualizada.
- Saíram `WorldBounds`, `WorldEdge::Barrier`, as paredes e as paradas pelo centro.
  `Script::onWorldEdge` virou `onWorldWrap(WorldWrapHit{axis, side})`, avisado quando a física
  leva um corpo dinâmico ou um personagem através de uma emenda.
- Arquivos antigos com `"edge": "Barrier"` carregam como mundos circulares do mesmo tamanho, com um
  aviso no log.
- Painel World: tamanho por eixo, com undo, que restaura também as posições. *View/Show World Seams*
  desenha as emendas (as duas, quando o mundo é menor que o alcance).

### WorldOrigin: a origem da física
- `math/WorldOrigin.h`: uma `GlobalPosition` `int64` que fica sempre numa **grade de células**. A
  célula é uma potência de 2 de passos, no máximo 256 m e no máximo 1/8 do eixo (4 m num mundo de
  48 m).
- A origem segue o foco (`setPhysicsFocus`, ou a câmera principal) com histerese: só se move quando
  o foco passa de 5/8 de célula, e vai para a célula sob o foco. O deslocamento é um número inteiro
  de células, exato em inteiro e em `float`.
- Com células de 256 m, a origem fica a no máximo 160 m do foco, onde o `float` tem passo de 15 µm
  ou menos. Antes, o recentrar podia deixá-la a até 2 km.
- O Jolt recebe `p − origem` em `float`. `Scene::worldOrigin()` informa a origem atual, e
  `Scene::setWorldOrigin(p)` a fixa (com `std::nullopt`, ela volta a seguir o foco).
- Cada corpo vai para a cópia mais próxima da origem, eixo por eixo, com o seu `L`. Assim, em
  qualquer tamanho de mundo, os dois lados de uma emenda são vizinhos para o Jolt, que **colide
  através da emenda**.
- **Corpos fantasma:** a janela `float` tem uma emenda própria, a meia volta da origem. Num mundo
  pequeno ela cai no meio da ação. Por isso, nos eixos de até 2048 m, os corpos estáticos ganham
  cópias a ±L, para o chão e as paredes existirem dos dois lados dela. As cópias fazem parte da
  forma do próprio corpo (uma forma composta), não são corpos à parte: algo que rola de uma cópia
  para a próxima continua no mesmo corpo, onde o Jolt remove as quinas internas. Com corpos
  separados, uma bola a 9 m/s era jogada para cima a 2,3 m/s na junta; agora sobe 0,06 m/s.
  A forma é refeita quando o tamanho do mundo ou a rotação do corpo mudam.
- **Chão nos cenários:** um único corpo de chão por cenário (os ladrilhos são só desenho). Um
  colisor por ladrilho dá a mesma batida em cada junta.
- **Limite:** dois corpos dinâmicos de lados opostos da emenda da janela não colidem entre si. Com
  o foco perto da ação, essa emenda fica a meio mundo dela. Um corpo maior que L/2 pode encostar na
  própria cópia.

### Renderização na emenda (`NOVA_WRAP_RENDER_MODES`)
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

### Cenários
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

## Scalar.h, Vec3, Quat e ângulos binários (feito)

O `math/Fixed.h` e o `math/Rotation.h` saíram; no lugar:

- **`math/Scalar.h`**: `Fixed<Int, F>` para `i8`, `i16`, `i32` (sobre o `fpm`) e `i64` (próprio: soma,
  subtração, comparação e conversão; sem produto, que pediria 128 bits). `Q<I, F>` dá o formato pelos
  bits inteiros e fracionários. `mul`/`div`/`convert` misturam tamanhos.
- **Dimensões**: cada grandeza é um tipo próprio (`Fixed<Int, F, Tag>`), mesmo quando o formato
  coincide (`Restitution` e `Unit` são Q1.30 e não se misturam). A precisão sai da regra (o menor passo
  move no máximo 3,8 µm em 1/60 s) e o tamanho é o menor inteiro que cobre a faixa; os bits que sobram
  vão para a fração. `Length` Q13.18, `Distance` Q14.17, `GlobalLength` Q45.18, `Speed` Q14.17,
  `Acceleration` Q11.20, `Mass` Q17.14, `Force` Q23.8, `Unit` Q1.30, `Scale` Q11.20, `Friction` Q5.10
  (16 bits), `Restitution` Q1.30, `Damping` Q10.21, `GravityFactor` Q5.10 (16 bits), `Frequency`
  Q11.20, `DampingRatio` Q1.14 (16 bits). Não há mais um `Scalar` genérico: o que não é estado da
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
- **`math/Quat.h`**: `QuatT<T>` (`Quat` = Q1.30, `Quat16` = Q1.14) com tudo do antigo `Rotation.h`:
  `EulerOrder`, `fromEuler`/`toEuler` nas seis ordens, `slerp`, `nlerp`, `angleBetween`,
  `rotateTowards`, `renormalized`, além de eixo-ângulo, composição e rotação de vetores.

Câmera (`fovY` em `Angle`, distâncias em `Length`/`Distance`), luzes (raio em `Length`; a intensidade é `float`, dado de render), `RotatorComponent`
(`AngleSpeed`), limites e motor da hinge (`angleMin`/`angleMax`, `motorSpeed`/`motorAngle`) e o
`maxSlope` do personagem passaram a ponto fixo, assim como o `LocalTransform` das hierarquias (posição em
`GlobalLengthVec` Q45.18, que cabe qualquer offset, rotação `Quat`, escala `ScaleVec`; só o giro de
offsets acima de 8 km passa por `double`). As cenas estão na versão 2 (ângulos em graus, velocidades
angulares em graus/s); as de versão 1 são migradas na leitura.

A animação também: o tempo de cada clipe é um `Duration` (avançar, dar a volta e parar nas pontas são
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
passos de um frame (antes `glm::slerp`, que chama `std::acos`) usam essa trigonometria.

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

## Streaming por blocos (feito)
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

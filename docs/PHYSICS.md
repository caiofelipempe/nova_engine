# Física (Jolt Physics)

A física 3D usa o [Jolt Physics](https://github.com/jrouwe/JoltPhysics) (multi-thread, usado em Horizon Forbidden West), atrás da interface `physics::PhysicsWorld` — mesmo esquema de backends do RHI (`NOVA_PHYSICS_JOLT`). Nenhum header do Jolt vaza para a API pública.

```cpp
auto box = scene().createEntity("Crate");
box.add<nova::MeshComponent>(renderer().cube());
box.add<nova::RigidBodyComponent>();                    // dinâmico, 1 kg
box.add<nova::BoxColliderComponent>();                  // opcional: sem collider usa uma caixa do tamanho do scale

ground.add<nova::RigidBodyComponent>(nova::physics::BodyType::Static);

scene().setLinearVelocity(ball, dir * 25.0f);           // também addForce / addImpulse
if (auto hit = scene().raycast(origin, dir)) hit->entity.name();

struct Bomb : nova::Script {                            // eventos de colisão nos scripts
    void onCollision(const nova::Collision& c) override {
        // c.other, c.point / c.otherPoint, c.normal (empurra este corpo para fora),
        // c.surfaceNormal (minha face que tocou) e c.otherSurfaceNormal (a face do outro)
    }
};
```

## Consultas (queries)

```cpp
scene().raycast(origin, dir, maxDist, ignoreEntity);
// Sweep tests (shape casts): movem uma forma ao longo de uma direção e reportam o primeiro contato
scene().sweepSphere(origin, radius, dir);
scene().sweepBox(center, halfExtents, rotation, dir);
scene().sweepCapsule(center, radius, halfHeight, rotation, dir);
scene().sweepAll(shapeDesc, pos, rot, dir);                    // todos ao longo do caminho, mais próximo primeiro
scene().sweepEntity(player, velocity, dist);                   // varre o collider da própria entidade, ignorando-a
```

Cada hit traz `entity`, `point`, `distance` (0 = já encostado no início) e três normais:

| Campo | Significado | Uso típico |
|---|---|---|
| `normal` | normal de **contato** (direção de separação), aponta para quem consultou | deslizar, empurrar para fora |
| `hitSurfaceNormal` | face do corpo **atingido** voltada para o contato | "é chão andável?", decalques |
| `sweptSurfaceNormal` / `sweptPoint` | face/ponto da forma **varrida** no instante do impacto (zero em raycasts) | "qual face minha bateu?", alinhar ao pousar |

Em superfícies lisas (esfera numa face) as três coincidem; em arestas e vértices divergem. As normais de superfície usam a *supporting face* voltada para o outro corpo (não o ponto), então continuam corretas quando o contato cai exatamente numa quina; em formas curvas (esfera, cápsula) usa-se a normal no ponto. Os eventos de contato (`physics::ContactEvent`, `Script::onCollision`) trazem o mesmo par de normais e de pontos. No backend, `PhysicsWorld::raycast/sweep/sweepAll/sweepBody` aceitam um `QueryFilter` (ignorar um corpo, incluir sensores).

## Corpos e colliders

- Corpos **Static**, **Kinematic** (seguem o transform do ECS e empurram os dinâmicos) e **Dynamic**; colliders Box, Sphere, Capsule e Cylinder com offset, **ConvexHull** (poliedro: envoltória convexa dos vértices de uma malha, qualquer tipo de corpo) e **MeshCollider** (malha de triângulos exata, para cenário estático/kinematic — num corpo dinâmico vira a envoltória); tamanhos multiplicados pelo scale. Malhas vazias usam a `MeshComponent` da entidade.
- Edições durante o Play valem na hora (propriedades no lugar; tipo, massa, colliders e escala reconstroem o corpo mantendo a velocidade); `continuousCollision` para corpos rápidos; travas de eixo (`locks`); vários colliders numa entidade (com `rotation`) formam uma forma composta.
- **Contatos e filtros:** `Script::onCollision` / `onCollisionEnd` (um início e um fim por par de corpos, também ao destruir ou adormecer) e `onTriggerEnter` / `onTriggerExit` para sensores; 32 camadas de colisão com matriz e nomes em `Scene::physicsSettings()` (salvos na cena, junto com a gravidade); máscara de camadas em todas as consultas e `overlap` / `overlapSphere` / `overlapBox`.
- **Joints** (`JointComponent`: fixed, point, hinge, slider, distance) com limites, motor, mola e força de quebra (`Script::onJointBreak`); `EntityRef` liga à outra entidade e é remapeado em prefabs.
- **Character controller** (`CharacterControllerComponent`, o `CharacterVirtual` do Jolt): scripts definem `velocity`; desliza em paredes, sobe degraus e rampas, gruda no chão, empurra corpos e é visto por consultas e sensores.

## Simulação

- Passo fixo exato (`Duration`, 60 Hz) com acumulador; transforms dos dinâmicos são escritos de volta no ECS.
- **Movimento suave:** um corpo cinemático movido num quadro com vários passos anda o mesmo tanto em cada passo. `Scene::interpolatePhysics` (ligado por padrão) desenha corpos dinâmicos, cinemáticos e personagens entre as poses dos dois últimos passos, pelo tempo que sobrou, no máximo um passo atrás. Os transforms guardam a pose simulada. Câmeras que seguem um corpo usam `scene().renderTransform(e)`.
- `GameLayer` liga a simulação sozinho. No editor: **Play / Pause / Stop** (Stop restaura os transforms), gizmo arrasta corpos durante o Play.

## Ponto fixo e determinismo

O estado da simulação é em ponto fixo (`math/Scalar.h`, `Vec3.h`, `Quat.h`, lib `fpm` até 32 bits): `Fixed<Int, F>` de 8 a 64 bits, ângulos binários (`Angle`, 2³² = uma volta; `AngleSpeed` em voltas/s), rotação (`Quat`, Q1.30) e escala do transform, câmera e luzes, todos os campos dos componentes de física, juntas e personagem, e a gravidade, cada um com o ponto escolhido para o menor movimento que o Jolt resolve.

- Números entram direto (`rb.mass = 2.5f`, `box.halfExtents = {1, 0.5, 1}`, `t.rotation = glm::angleAxis(...)`) e são arredondados ali; contas e comparações com números também funcionam (`rb.friction > 0.5f`), e formatos diferentes não se misturam sem querer. `float` só sai explicitamente (`toFloat(v)`, `v.toGlm()`, `t.orientation()`): no Jolt, no renderer e no ImGui.
- Os arquivos guardam o decimal mais curto que volta aos mesmos bits; scripts recebem o tempo exato em `onUpdate(Duration)` (o `onUpdate(float)` continua como atalho).

**Determinismo entre plataformas:** com o estado em ponto fixo, o Jolt compilado com `CROSS_PLATFORM_DETERMINISTIC` e a trigonometria inteira (`NOVA_TRIG_STD=OFF`, que não é o padrão), a mesma cena dá os mesmos bits em qualquer build e plataforma (lockstep, replays). `scene().stateHash()` resume o estado; o teste `physics` confere um hash de referência gravado, igual em Debug e Release (só com a trigonometria inteira).

## Mundo e backend

- **Contrato global:** a engine fala com a física só em `GlobalPosition` (`physics::PhysicsWorld`); o Jolt implementa um contrato `float` local e é envolvido pelo `TorusWorld`, o único lugar onde posições viram `float`. Um motor que trabalhe em inteiros implementa `PhysicsWorld` direto: `scene().startSimulation(makeScope<MeuMundo>())`.
- **Jolt direto, em relação a um `WorldOrigin`:** corpos, juntas e personagens vão para um único mundo Jolt, com os ids dele, em `float` medido a partir do `WorldOrigin` (`scene().worldOrigin()`). O `WorldOrigin` é uma posição `int64` numa grade de células de até 256 m. Ele segue a câmera (ou `scene().setPhysicsFocus(p)`) com histerese, ou fica fixo com `scene().setWorldOrigin(p)`. Cada corpo vai para a cópia mais próxima da origem. Em mundos pequenos, os estáticos levam na própria forma cópias a uma volta, para existirem dos dois lados da emenda da janela sem quinas entre as cópias. Com o [streaming por blocos](WORLD_SPACE.md#streaming-por-blocos) ligado, o que está fora do anel de física fica dormente. Consultas e colisões usam `GlobalPosition`. Veja [docs/WORLD_SPACE.md](WORLD_SPACE.md).
- **Mundo sempre circular** (`scene().setWorldSize(WorldSize::meters(60, 0, 60))`, salvo na cena): cada eixo tem um tamanho (padrão 16 384 m; 0 = o padrão) e dá a volta. As posições `int64` Q45.18 dão a volta sozinhas, `b - a` é sempre o caminho mais curto, e o Jolt colide através da emenda. `Script::onWorldWrap` avisa quando a física leva um corpo de um lado para o outro.
- Estrutura: frontend (`physics/PhysicsWorld.h`, `scene/PhysicsComponents.h`, `scene/ScenePhysics.cpp`) separado do backend (`physics/backend/`: contrato `float` local, `TorusWorld` e Jolt). Testes em `tests/PhysicsFeatureTests.cpp`.

# Reflexão, cenas e hierarquia

Componentes e scripts são descritos **uma vez** com reflexão (API fluente, sem macros); a partir disso a engine e o editor derivam o inspetor, o *Add Component*, a serialização de cenas, o Play/Stop e o *Duplicate*:

```cpp
nova::reflect::type<Health>("Health")
    .field("current", &Health::current, {.min = 0, .max = 1000})
    .field("invulnerable", &Health::invulnerable, {.tooltip = "Ignores all damage"})
    .component();

nova::AssetDatabase assets(&renderer);
assets.setRoot("assets");                                    // GUIDs em <arquivo>.meta
assets.instantiate(assets.findByPath("models/crate/crate.gltf")->guid, scene, {0, 0, 0});
nova::saveScene(scene, "assets/levels/forest.scene.json", assets.serializeOptions());
nova::loadScene(scene, "assets/levels/forest.scene.json", assets.serializeOptions());
```

- Cenas em JSON legível e estável para diff (`"format": "nova.scene"`): enums por nome, malhas/texturas por referência de asset (`"asset:<guid>#0"`) ou nome, floats curtos e exatos, ordem de campos preservada.
- Prefabs (`.prefab.json`): `serializePrefab`/`instantiatePrefab` ou `AssetDatabase::createPrefab`/`instantiate`; posições relativas à primeira entidade, UUIDs novos a cada instância.
- Toda entidade tem um UUID (`IdComponent`) que sobrevive a salvar/abrir e ao Play/Stop.
- Arquivos antigos continuam abrindo: campos novos usam o padrão, componentes/scripts desconhecidos são ignorados com aviso.
- Os componentes da engine são refletidos em [engine/src/nova/reflect/EngineTypes.cpp](../engine/src/nova/reflect/EngineTypes.cpp).

## Hierarquia

Uma entidade pode ser filha de outra e segue o pai, mantendo o deslocamento dela (posição, rotação e escala no referencial do pai):

```cpp
wheel.setParent(car);                       // mantém a pose no mundo; recusa laços
car.transform().position = {20, 0, 0};      // a roda vai junto (no próximo update, ou scene.updateTransforms())
scene.setLocalTransform(wheel, {{2, 0, 1}, glm::dquat(1, 0, 0, 0), glm::dvec3(1)}); // deslocamento do pai
for (nova::Entity c : car.children()) { /* ... */ }  // e parent(), scene.descendantsOf(car)
```

- O `TransformComponent` continua sendo a pose **no mundo** (posição `int64`): renderização, física e ferramentas não mudam. O `ParentComponent` guarda só a referência ao pai (por UUID, salva e remapeada em prefabs); o deslocamento sai das poses salvas.
- A cena põe os filhos no lugar antes dos scripts, depois deles e depois da física (`Scene::update`), e antes de desenhar. Um filho movido por outra coisa (script, gizmo, o próprio corpo dinâmico) fica onde foi posto e passa a ter o deslocamento dali. Corpos estáticos e cinemáticos filhos seguem o pai; um dinâmico se move sozinho.
- Apagar um pai apaga os descendentes; duplicar copia a subárvore (os filhos copiados seguem a cópia); um prefab leva os descendentes, e um pai que fica de fora é esquecido. Os filhos de um corpo interpolado são desenhados com ele.
- Modelos glTF chegam com a árvore dos nós: uma raiz com o nome do arquivo e cada nó sob o seu pai (nós sem malha viram transforms vazios; primitivas extras de uma malha, filhas do nó). Mover a raiz move o modelo inteiro. Animações e esqueletos: [ANIMATION.md](ANIMATION.md).
- No editor, a *Hierarchy* é uma árvore: arraste uma entidade para outra para torná-la filha, ou para o espaço vazio abaixo para virar raiz (com desfazer). Duplicar e apagar agem nas raízes da seleção.

# Animação e skinning

Um modelo glTF chega com a árvore dos seus nós (veja [Hierarquia](SCENES.md#hierarquia)). A animação escreve a pose local desses nós.

## Clipes

As animações do glTF (posição, rotação e escala por nó; passo, linear ou spline cúbica) viram `AnimationClip`s. Um modelo animado ganha um `AnimatorComponent` na raiz, que toca o primeiro clipe e escreve a pose local dos nós (`clip`, `speed`, `loop`, `playing`).

- Cada canal acha o nó pelo caminho de nomes a partir da raiz ("Porta/Dobradiça"), então sobrevive a salvar, duplicar e prefabs.
- O clipe é salvo por referência (`"asset:<guid>#<índice>"`) e resolvido pela fonte de animações da cena (`scene.setAnimationSource(assets.animationSource())`, que o editor já faz).
- O tempo não é salvo: uma cena aberta toca do início.
- Também dá para tocar um clipe próprio: `animator.data = std::make_shared<AnimationClip>(...)`.

## Troca e mistura

- `scene.playAnimation(e, clipe, Duration::fromSeconds(0.3))` troca de clipe com um cross-fade (o anterior continua tocando enquanto some).
- `scene.blendAnimation(e, clipe, peso, sync)` mistura outro clipe com um peso relativo ao principal (peso 0 remove; com `sync`, segue a fase do principal, como andar e correr com os passos juntos).
- Por nó e propriedade, os valores são a média pelos pesos (rotações como quatérnios); o que nenhum clipe anima fica como está.

## Máscaras por osso

`scene.blendAnimation(e, aceno, mix)` com um `AnimationMix` (`weight`, `sync`, `mode`, `mask`).

A máscara lista caminhos de nós ("Quadril/Tronco"), cada um valendo para o nó e tudo abaixo dele.

- No modo `Override`, a camada substitui o resultado das outras pelo seu peso (0 a 1), em ordem: com peso 1 e máscara no tronco, a parte de cima acena enquanto o clipe principal anda com o resto.
- No modo `Average` (o padrão), a camada entra na média só nos nós da máscara.

As camadas não são salvas.

## Eventos

`AnimationClip::events` marca momentos do clipe (`{0.4f, "passo", 1.0f}`: tempo, nome e um valor). Quando o tempo do clipe passa por um evento (para a frente ou para trás, em cada volta de um clipe em laço, uma vez num clipe sem laço), os scripts da entidade recebem `onAnimationEvent`, e `scene.animationEvents()` lista os do último update.

- Um evento em 0 dispara quando o clipe começa e a cada volta.
- Dispara o clipe principal e as camadas misturadas com `AnimationMix::events`; um clipe sumindo num fade não dispara.
- O glTF não tem eventos: acrescente numa cópia do clipe.

## No editor

No editor, o inspetor do Animator escolhe o clipe pelo nome: primeiro os do próprio modelo da entidade, depois os de outros modelos do projeto (`AssetDatabase::animationNames`); a referência aparece na dica do campo.

O exemplo `assets/models/windmill/windmill.gltf` (na cena de demonstração) tem dois clipes, "spin" e "wobble".

## Skinning

Malhas com esqueleto (`MeshData::skin`: até 4 juntas e pesos por vértice, num buffer à parte; malhas rígidas não pagam nada).

- **Do glTF:** o glTF traz os esqueletos (juntas pelo caminho de nomes, matrizes de ligação inversas) e os pesos; a malha ganha um `SkinComponent` (`root`, a raiz do modelo, e `skin`, a referência ao esqueleto, resolvida pela fonte de esqueletos da cena: `scene.setSkinSource(assets.skinSource())`).
- **Pose:** as juntas são as entidades dos nós: a animação, scripts ou o gizmo as movem, e o vertex shader deforma a malha com as matrizes delas, calculadas a cada quadro em dupla precisão relativas à malha (exatas longe da origem).
- **Ray tracing:** as sombras seguem a deformação: a cada quadro, um compute shader (`skin.comp`) deforma os vértices de cada malha com esqueleto num buffer próprio e o BLAS dela é reajustado (refit, `CommandList::updateBLAS`, BLAS criado com `allowUpdate`); objetos que somem por 2 s têm esses recursos liberados.
- **Picking:** o picking do editor também acerta a pose atual (`Scene::skinPose` dá as matrizes das juntas e `MeshData::posed` a malha deformada, com a mesma conta dos shaders).

O sandbox tem o cenário **Skinning** (colunas que dobram).

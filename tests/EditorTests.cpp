// Headless tests of the editor framework's logic (no window, no GPU, no ImGui frame).
#include <nova/editor/Editor.h>

#include <cmath>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

using namespace nova;
using namespace nova::editor;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const char* expr, const char* file, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAILED: %s (%s:%d)\n", expr, file, line);
    }
}
#define CHECK(x) check((x), #x, __FILE__, __LINE__)

// Context + registry over a scene, as the editor wires them.
struct Fixture {
    Scene scene{"test"};
    EditorContext ctx{scene};
    Registry registry{ctx};
    Fixture() { ctx.setRegistry(&registry); }
};

struct CountingPanel : Panel {
    int* attached;
    int* detached;
    CountingPanel(std::string title, int* a, int* d) : Panel(std::move(title)), attached(a), detached(d) {}
    void onAttach(EditorContext&) override { ++*attached; }
    void onDetach(EditorContext&) override { ++*detached; }
    void onImGui(EditorContext&) override {}
};

struct Health {
    float current = 100.0f;
};

// ------------------------------------------------------------------ chords --
void keyChordParsing() {
    auto c = KeyChord::parse("Ctrl+Shift+S");
    CHECK(c && c->key == Key::S && c->ctrl && c->shift && !c->alt);
    CHECK(c && c->toString() == "Ctrl+Shift+S");

    CHECK((KeyChord::parse(" ctrl + p ") == KeyChord{Key::P, true, false, false})); // case + spaces
    CHECK(KeyChord::parse("Delete")->key == Key::Delete);
    CHECK(KeyChord::parse("del")->key == Key::Delete);
    CHECK(KeyChord::parse("F5")->key == Key::F5);
    CHECK(KeyChord::parse("Shift+F12")->toString() == "Shift+F12");
    CHECK(KeyChord::parse("Alt+7")->key == Key::D7);
    CHECK(KeyChord::parse("Escape")->toString() == "Escape");
    CHECK(KeyChord::parse("Esc")->toString() == "Escape"); // alias -> canonical name

    CHECK(!KeyChord::parse(""));
    CHECK(!KeyChord::parse("Ctrl"));        // modifiers only
    CHECK(!KeyChord::parse("Ctrl+Foo"));    // unknown key
    CHECK(!KeyChord::parse("A+B"));         // two main keys
    CHECK(!KeyChord::parse("F13"));         // out of range
    CHECK(!KeyChord::parse("Ctrl++S"));     // empty token
    CHECK(KeyChord{}.toString().empty());
}

void menuPathSplitting() {
    auto parts = splitMenuPath("File//Recent/scene.json/");
    CHECK(parts.size() == 3 && parts[0] == "File" && parts[1] == "Recent" && parts[2] == "scene.json");
    CHECK(splitMenuPath("").empty());
}

// --------------------------------------------------------------- commands --
void commands() {
    Fixture f;
    int runs = 0;
    Command& c = f.registry.command("Tools/Bake", [&](EditorContext&) { ++runs; }, "Ctrl+B");
    CHECK(c.id == "Tools/Bake" && c.menuPath == "Tools/Bake");
    CHECK(c.shortcut == (KeyChord{Key::B, true, false, false}));
    CHECK(f.registry.execute("Tools/Bake") && runs == 1);

    // Same id replaces (no duplicates); references to stored commands stay valid while others are added.
    f.registry.command("Tools/Bake", [&](EditorContext&) { runs += 10; });
    CHECK(f.registry.commands().size() == 1);
    for (int i = 0; i < 100; ++i) f.registry.command("Tools/Other " + std::to_string(i), [](EditorContext&) {});
    CHECK(c.id == "Tools/Bake"); // still the same element
    f.registry.execute("Tools/Bake");
    CHECK(runs == 11);

    bool enabled = false;
    Command gated;
    gated.id = "gated";
    gated.execute = [&](EditorContext&) { ++runs; };
    gated.isEnabled = [&](EditorContext&) { return enabled; };
    f.registry.command(std::move(gated));
    CHECK(!f.registry.execute("gated"));
    enabled = true;
    CHECK(f.registry.execute("gated") && runs == 12);

    CHECK(!f.registry.execute("missing"));
    CHECK(f.registry.removeCommand("gated") && !f.registry.findCommand("gated"));

    // Invalid shortcut text: command still registered, without a shortcut.
    Log::core().set_level(spdlog::level::off);
    Command& bad = f.registry.command("Tools/Bad", [](EditorContext&) {}, "Ctrl+Nope");
    Log::core().set_level(spdlog::level::warn);
    CHECK(!bad.shortcut.valid());
}

// ----------------------------------------------------------------- panels --
void panels() {
    int attached = 0, detached = 0;
    {
        Fixture f;
        f.registry.panel<CountingPanel>("A", &attached, &detached);
        CHECK(attached == 0); // not attached before the editor starts
        f.registry.attachAll();
        CHECK(attached == 1);

        f.registry.panel<CountingPanel>("B", &attached, &detached); // registered later: attached immediately
        CHECK(attached == 2);

        f.registry.panel<CountingPanel>("A", &attached, &detached); // same title replaces
        CHECK(detached == 1 && attached == 3 && f.registry.panels().size() == 2);

        CHECK(f.registry.findPanel("B") != nullptr);
        CHECK(f.registry.findPanel<CountingPanel>() != nullptr);
        CHECK(f.registry.removePanel("B") && detached == 2 && !f.registry.findPanel("B"));
        CHECK(!f.registry.removePanel("B"));
    }
    CHECK(detached == 3); // remaining panel detached when the registry goes away
}

// ------------------------------------------------------- component editors --
void componentEditors() {
    Fixture f;
    float drawnWith = 0.0f;
    bool sawEntity = false, sawContext = false;
    f.registry.component<Health>("Health", [&](Health& h) { drawnWith = h.current; });
    f.registry.component<TransformComponent>("Transform", [&](TransformComponent&, Entity e) { sawEntity = e.valid(); });
    f.registry.component<NameComponent>("Name", [&](NameComponent&, Entity, EditorContext& c) { sawContext = &c == &f.ctx; });

    Entity e = f.scene.createEntity("E");
    const ComponentEditor* health = nullptr;
    for (auto& ed : f.registry.componentEditors())
        if (ed.name == "Health") health = &ed;
    CHECK(health && !health->has(e));
    health->add(e);
    CHECK(health->has(e));
    e.get<Health>().current = 42.0f;
    health->draw(e, f.ctx);
    CHECK(drawnWith == 42.0f);
    health->remove(e);
    CHECK(!e.has<Health>());

    for (auto& ed : f.registry.componentEditors())
        if (ed.has(e)) ed.draw(e, f.ctx);
    CHECK(sawEntity && sawContext); // all three draw signatures dispatched

    // Same name replaces; removal by name.
    f.registry.component<Health>("Health", [](Health&) {});
    CHECK(f.registry.componentEditors().size() == 3);
    CHECK(f.registry.removeComponentEditor("Health") && f.registry.componentEditors().size() == 2);
}

struct TestPlugin : Plugin {
    void onRegister(Registry& r) override {
        r.command("Test/Hello", [](EditorContext&) {});
        r.component<Health>("Health", [](Health&) {});
    }
};

void plugins() {
    Fixture f;
    f.registry.plugin<TestPlugin>();
    CHECK(f.registry.findCommand("Test/Hello") != nullptr);
    CHECK(f.registry.componentEditors().size() == 1);
}

// ---------------------------------------------------------------- context --
void selection() {
    Fixture f;
    int changes = 0;
    Entity last;
    f.ctx.selectionChanged.connect([&](Entity e) {
        ++changes;
        last = e;
    });
    Entity a = f.scene.createEntity("A");
    f.ctx.select(a);
    f.ctx.select(a); // same: no signal
    CHECK(changes == 1 && last == a && f.ctx.selected() == a);

    f.scene.destroyEntity(a);
    f.ctx.validateSelection();
    CHECK(changes == 2 && !f.ctx.selected().valid());
    f.ctx.select(a); // destroyed entity = clear (already clear: no signal)
    CHECK(changes == 2);
}

void playPauseStop() {
    Fixture f;
    Entity ground = f.scene.createEntity("Ground");
    ground.transform().position = {0, -0.5f, 0};
    ground.transform().scale = {50, 1, 50};
    ground.add<RigidBodyComponent>(physics::BodyType::Static);
    Entity box = f.scene.createEntity("Box");
    box.transform().position = {0, 5, 0};
    box.add<RigidBodyComponent>();

    std::vector<PlayState> states;
    f.ctx.playStateChanged.connect([&](PlayState s) { states.push_back(s); });

    f.ctx.play();
    CHECK(f.ctx.playState() == PlayState::Play && f.scene.isSimulating());
    for (int i = 0; i < 30; ++i) f.scene.update(1.0f / 60.0f);
    const double fallen = box.transform().position.toMeters().y;
    CHECK(fallen < 4.9f);

    f.ctx.pause();
    f.ctx.play(); // resume: must not take a new snapshot
    for (int i = 0; i < 30; ++i) f.scene.update(1.0f / 60.0f);
    CHECK(box.transform().position.toMeters().y < fallen);

    const u64 boxId = box.uuid();
    f.ctx.select(box);
    f.ctx.stop();
    CHECK(f.ctx.playState() == PlayState::Edit && !f.scene.isSimulating());
    // Stop rebuilds the scene from the snapshot: handles change, UUIDs don't.
    Entity restored = f.scene.findEntityByUuid(boxId);
    CHECK(restored.valid());
    if (restored.valid()) CHECK(std::abs(restored.transform().position.toMeters().y - 5.0f) < 1e-4f);
    CHECK(f.ctx.selected() == restored); // selection follows the UUID
    CHECK((states == std::vector<PlayState>{PlayState::Play, PlayState::Pause, PlayState::Play, PlayState::Edit}));

    f.ctx.stop(); // no-op in Edit
    f.ctx.pause();
    CHECK(states.size() == 4);
}

struct Spinner : Script {
    float speed = 1.0f;
    void onUpdate(float dt) override { transform().rotateLocal(Angle::fromRadians(speed * dt), UnitVec(0.0, 1.0, 0.0)); }
};

void stopRestoresWholeScene() {
    Fixture f;
    reflect::type<Spinner>("TestSpinner").field("speed", &Spinner::speed).script();
    Entity keep = f.scene.createEntity("Keep");
    keep.addScript<Spinner>().speed = 3.0f;
    Entity doomed = f.scene.createEntity("Doomed");
    doomed.add<PointLightComponent>().intensity = 42.0f;
    const u64 keepId = keep.uuid(), doomedId = doomed.uuid();
    int reloads = 0;
    f.ctx.sceneReloaded.connect([&] { ++reloads; });

    f.ctx.play();
    for (int i = 0; i < 10; ++i) f.scene.update(0.1f);
    CHECK(keep.transform().euler().y.radians() > 2.0); // the script ran
    f.scene.destroyEntity(doomed);             // gameplay destroys an entity
    f.scene.createEntity("Spawned");            // ... and spawns another
    f.ctx.stop();

    CHECK(reloads == 1);
    CHECK(!f.scene.findEntity("Spawned").valid());
    Entity back = f.scene.findEntityByUuid(doomedId);
    CHECK(back.valid() && back.has<PointLightComponent>() && back.get<PointLightComponent>().intensity == 42.0f);
    Entity k = f.scene.findEntityByUuid(keepId);
    CHECK(k.valid() && k.transform().rotation == glm::quat(1, 0, 0, 0)); // script effect undone
    auto* sc = k.valid() ? k.tryGet<ScriptComponent>() : nullptr;
    CHECK(sc && sc->scripts.size() == 1 && static_cast<Spinner&>(*sc->scripts[0]).speed == 3.0f); // script + field restored
}

void sceneFiles() {
    Fixture f;
    Entity e = f.scene.createEntity("Saved");
    e.transform().position = {1, 2, 3};
    const u64 savedId = e.uuid();
    const auto path = std::filesystem::temp_directory_path() / "nova_editor_test" / "level.scene.json";
    std::error_code ec;
    std::filesystem::remove_all(path.parent_path(), ec);

    std::string error;
    CHECK(f.ctx.saveScene(path, &error)); // creates the directory
    CHECK(f.ctx.scenePath() == path && f.scene.name() == "level");

    f.ctx.newScene();
    CHECK(f.scene.registry().view<IdComponent>().empty() && f.ctx.scenePath().empty());

    CHECK(f.ctx.openScene(path, &error));
    Entity loaded = f.scene.findEntity("Saved");
    CHECK(loaded.valid() && loaded.uuid() == savedId);
    if (loaded.valid()) CHECK(loaded.transform().position == glm::vec3(1, 2, 3));
    CHECK(!f.ctx.openScene(path.parent_path() / "missing.scene.json", &error) && !error.empty());
    // A malformed file: the open scene stays, so a save writes it (not an empty one) to its own file.
    const auto bad = path.parent_path() / "bad.scene.json";
    std::ofstream(bad) << R"({"format": "nova.scene", "version": 2, "entities": [{"scripts": [{"type": 5}]}]})";
    CHECK(!f.ctx.openScene(bad, &error) && f.ctx.scenePath() == path && f.scene.findEntity("Saved").valid());
    CHECK(f.ctx.saveScene(f.ctx.scenePath(), &error) && f.ctx.openScene(path, &error) && f.scene.findEntity("Saved").valid());
    std::filesystem::remove_all(path.parent_path(), ec);
}

struct Range {
    float lo = 0, hi = 1;
};
struct Spawner {
    Range delay;
    int count = 3;
};

void reflectedInspectors() {
    reflect::type<Range>("TestRange").field("lo", &Range::lo).field("hi", &Range::hi);
    reflect::type<Spawner>("TestSpawner").field("delay", &Spawner::delay).field("count", &Spawner::count).component();
    Fixture f;

    // component<T>() builds the inspector entry from reflection.
    ComponentEditor& ed = f.registry.component<Spawner>();
    CHECK(ed.name == "Test Spawner");
    Entity e = f.scene.createEntity("E");
    CHECK(!ed.has(e));
    ed.add(e);
    CHECK(ed.has(e) && e.get<Spawner>().count == 3);
    ed.remove(e);
    CHECK(!e.has<Spawner>());

    // addReflectedEditors registers the rest once, skips hidden ones (Id, Name) and keeps existing entries.
    f.registry.addReflectedEditors();
    const size_t n = f.registry.componentEditors().size();
    f.registry.addReflectedEditors();
    CHECK(f.registry.componentEditors().size() == n);
    bool hasTransform = false, hasId = false, hasScript = false;
    for (auto& c : f.registry.componentEditors()) {
        hasTransform |= c.name == "Transform";
        hasId |= c.name == "Id";
        hasScript |= c.name.rfind("Script: ", 0) == 0;
    }
    CHECK(hasTransform && !hasId && hasScript);

    // Field drawers: field-specific wins over type-based.
    const reflect::TypeInfo& spawner = *reflect::types().find<Spawner>();
    const reflect::FieldInfo& delay = *spawner.field("delay");
    CHECK(f.registry.findFieldDrawer(spawner, delay) == nullptr);
    f.registry.fieldDrawer<Range>([](Range&, const reflect::FieldInfo&, EditorContext&) { return false; });
    const FieldDrawer* byType = f.registry.findFieldDrawer(spawner, delay);
    CHECK(byType != nullptr);
    f.registry.fieldDrawer("TestSpawner", "delay", [](void*, const reflect::FieldInfo&, EditorContext&) { return true; });
    const FieldDrawer* byField = f.registry.findFieldDrawer(spawner, delay);
    CHECK(byField != nullptr && byField != byType);
    Range r;
    CHECK((*byField)(&r, delay, f.ctx));
}

// ------------------------------------------------------------------ phase 3 --
void undoStack() {
    UndoStack s;
    int value = 0;
    auto step = [&](int from, int to) { return UndoAction{"set " + std::to_string(to), [&, from] { value = from; }, [&, to] { value = to; }}; };
    value = 1; s.push(step(0, 1));
    value = 2; s.push(step(1, 2));
    CHECK(s.canUndo() && !s.canRedo() && s.undoName() == "set 2");
    CHECK(s.undo() && value == 1 && s.redoName() == "set 2");
    CHECK(s.redo() && value == 2);
    s.jumpTo(0);
    CHECK(value == 0 && s.position() == 0 && !s.undo());
    s.jumpTo(2);
    CHECK(value == 2);
    s.undo();
    value = 5; s.push(step(1, 5)); // new branch drops "set 2"
    CHECK(s.actions().size() == 2 && !s.canRedo() && s.undoName() == "set 5");
    s.setCapacity(1);
    CHECK(s.actions().size() == 1 && s.position() == 1);
    int notified = 0;
    s.changed.connect([&] { ++notified; });
    s.undo();
    s.clear();
    CHECK(notified == 2 && s.actions().empty());
}

void transactions() {
    Fixture f;
    Entity e = f.scene.createEntity("Crate");
    e.transform().position = {1, 0, 0};
    const u64 id = e.uuid();

    // Modification: one step, restored in place (same handle).
    f.ctx.edit("Move Crate", {e}, [&] { e.transform().position = {5, 0, 0}; });
    CHECK(f.ctx.undoStack().position() == 1 && f.ctx.undoStack().undoName() == "Move Crate");
    f.ctx.undo();
    CHECK(e.valid() && e.transform().position == glm::vec3(1, 0, 0));
    f.ctx.redo();
    CHECK(e.transform().position == glm::vec3(5, 0, 0));

    // A no-op edit records nothing.
    f.ctx.edit("Nothing", {e}, [] {});
    CHECK(f.ctx.undoStack().position() == 1);

    // Creation: undo deletes, redo brings back the same UUID with its components.
    auto created = f.ctx.recordCreation("Spawn", [&] {
        Entity a = f.scene.createEntity("A");
        a.add<PointLightComponent>().radius = 3.0f;
        f.scene.createEntity("B");
    });
    CHECK(created.size() == 2 && created[0].name() == "A" && created[1].name() == "B");
    const u64 aId = created[0].uuid();
    f.ctx.undo();
    CHECK(!f.scene.findEntityByUuid(aId).valid() && !f.scene.findEntity("B").valid());
    f.ctx.redo();
    Entity a = f.scene.findEntityByUuid(aId);
    CHECK(a.valid() && a.has<PointLightComponent>() && a.get<PointLightComponent>().radius == 3.0f);

    // Destruction: undo restores everything, including scripts; selection is cleaned.
    reflect::type<Spinner>("TestSpinner").field("speed", &Spinner::speed).script();
    e.addScript<Spinner>().speed = 7.0f;
    f.ctx.select(e);
    f.ctx.destroyEntities("Delete Crate", {e});
    CHECK(!f.scene.findEntityByUuid(id).valid() && f.ctx.selection().empty());
    f.ctx.undo();
    Entity back = f.scene.findEntityByUuid(id);
    CHECK(back.valid() && back.transform().position == glm::vec3(5, 0, 0));
    auto* sc = back.valid() ? back.tryGet<ScriptComponent>() : nullptr;
    CHECK(sc && sc->scripts.size() == 1 && static_cast<Spinner&>(*sc->scripts[0]).speed == 7.0f);
    f.ctx.redo();
    CHECK(!f.scene.findEntityByUuid(id).valid());

    // Interactive transaction (tools): begin, change over several frames, commit once.
    Entity t = f.scene.createEntity("Tool target");
    auto tx = f.ctx.beginEdit("Drag", {t});
    for (int i = 0; i < 5; ++i) t.transform().position += glm::vec3(1.0f, 0.0f, 0.0f);
    const size_t before = f.ctx.undoStack().position();
    CHECK(tx.commit() && f.ctx.undoStack().position() == before + 1);
    CHECK(!tx.active() && !tx.commit()); // committing twice does nothing
}

void automaticTracking() {
    Fixture f;
    Entity e = f.scene.createEntity("Lamp");
    f.ctx.select(e);
    f.ctx.updateEditTracking(false); // baseline

    e.transform().position = {0, 3, 0};    // e.g. a slider being dragged...
    f.ctx.updateEditTracking(true);        // ...still held: nothing yet
    e.transform().position = {0, 4, 0};
    f.ctx.updateEditTracking(true);
    CHECK(f.ctx.undoStack().position() == 0);
    f.ctx.updateEditTracking(false);       // released: one step for the whole drag
    CHECK(f.ctx.undoStack().position() == 1 && f.ctx.undoStack().undoName() == "Edit Lamp");
    f.ctx.updateEditTracking(false);       // no further change: nothing new
    CHECK(f.ctx.undoStack().position() == 1);

    f.ctx.undo();
    CHECK(e.transform().position == glm::vec3(0, 0, 0));
    f.ctx.updateEditTracking(false);       // the undo itself is not recorded as an edit
    f.ctx.updateEditTracking(false);
    CHECK(f.ctx.undoStack().position() == 0 && f.ctx.undoStack().canRedo());

    // Edits in consecutive frames are a step each: none is taken for the starting state.
    e.transform().position = {1, 0, 0};
    f.ctx.updateEditTracking(false);
    e.transform().position = {2, 0, 0};
    f.ctx.updateEditTracking(false);
    CHECK(f.ctx.undoStack().position() == 2);
    f.ctx.undo();
    CHECK(e.transform().position == glm::vec3(1, 0, 0));
    f.ctx.undo();
    CHECK(e.transform().position == glm::vec3(0, 0, 0) && f.ctx.undoStack().position() == 0);

    // Changing the selection re-baselines (no step for the other entity's existing state).
    Entity other = f.scene.createEntity("Other");
    other.transform().scale = glm::vec3(3);
    f.ctx.select(other);
    f.ctx.updateEditTracking(false);
    CHECK(f.ctx.undoStack().position() == 0);

    // While playing nothing is recorded (Stop restores the scene anyway).
    f.ctx.play();
    other.transform().position = {7, 7, 7};
    f.ctx.updateEditTracking(false);
    f.ctx.stop();
    f.ctx.updateEditTracking(false);
    CHECK(f.ctx.undoStack().position() == 0);
}

void trackingManyEntities() {
    // Of a large selection only what changed is recorded, components added or removed included.
    Fixture f;
    std::vector<Entity> all;
    for (int i = 0; i < 50; ++i) all.push_back(f.scene.createEntity("E" + std::to_string(i)));
    f.ctx.setSelection(all);
    f.ctx.updateEditTracking(false);
    all[7].transform().position = {0, 1, 0};
    f.ctx.updateEditTracking(false);
    CHECK(f.ctx.undoStack().position() == 1 && f.ctx.undoStack().undoName() == "Edit E7");
    all[8].add<PointLightComponent>();
    all[9].transform().scale = glm::vec3(2);
    f.ctx.updateEditTracking(false);
    CHECK(f.ctx.undoStack().position() == 2 && f.ctx.undoStack().undoName() == "Edit 2 entities");
    f.ctx.undo();
    CHECK(!all[8].has<PointLightComponent>() && all[9].transform().scale == glm::vec3(1));
    CHECK(all[7].transform().position == glm::vec3(0, 1, 0));
    f.ctx.redo();
    CHECK(all[8].has<PointLightComponent>() && all[9].transform().scale == glm::vec3(2));
    f.ctx.updateEditTracking(false);
    f.ctx.updateEditTracking(false);
    CHECK(f.ctx.undoStack().position() == 2 && !f.ctx.undoStack().canRedo());
    f.ctx.undo();
    f.ctx.undo();
    CHECK(all[7].transform().position == glm::vec3(0, 0, 0));
}

void multiSelection() {
    Fixture f;
    Entity a = f.scene.createEntity("A"), b = f.scene.createEntity("B"), c = f.scene.createEntity("C");
    int changes = 0;
    f.ctx.selectionChanged.connect([&](Entity) { ++changes; });
    f.ctx.select(a);
    f.ctx.addToSelection(b);
    CHECK(f.ctx.selection().size() == 2 && f.ctx.selected() == b && f.ctx.isSelected(a));
    f.ctx.addToSelection(a); // re-adding makes it primary, no duplicate
    CHECK(f.ctx.selection().size() == 2 && f.ctx.selected() == a);
    f.ctx.toggleSelection(c);
    f.ctx.toggleSelection(b);
    CHECK(f.ctx.selection().size() == 2 && f.ctx.isSelected(c) && !f.ctx.isSelected(b));
    f.ctx.setSelection({a, Entity{}, a, b});
    CHECK(f.ctx.selection().size() == 2 && f.ctx.selected() == b); // invalid/duplicates dropped
    f.scene.destroyEntity(b);
    f.ctx.validateSelection();
    CHECK(f.ctx.selection().size() == 1 && f.ctx.selected() == a);
    CHECK(changes == 7); // select, add, re-add (new primary), toggle, toggle, setSelection, validate

    // Stop restores the whole selection by UUID.
    f.ctx.setSelection({a, c});
    const u64 aId = a.uuid(), cId = c.uuid();
    f.ctx.play();
    f.ctx.stop();
    CHECK(f.ctx.selection().size() == 2 && f.ctx.selection()[0].uuid() == aId && f.ctx.selected().uuid() == cId);
}

struct CountingTool : Tool {
    int* activations;
    CountingTool(std::string name, int* a) : Tool(std::move(name), "B"), activations(a) {}
    void onActivate(EditorContext&) override { ++*activations; }
};

void tools() {
    int activations = 0;
    Fixture f;
    f.registry.tool<CountingTool>("First", &activations);
    f.registry.tool<CountingTool>("Second", &activations);
    CHECK(f.ctx.activeTool() == nullptr);
    f.registry.attachAll();
    CHECK(f.ctx.activeTool() == f.registry.findTool("First") && activations == 1); // first tool active
    Command* cmd = f.registry.findCommand("tool.Second");
    CHECK(cmd && cmd->menuPath == "View/Tools/Second" && cmd->shortcut.key == Key::B);
    CHECK(f.registry.execute("tool.Second") && f.ctx.activeTool() == f.registry.findTool("Second") && activations == 2);
    CHECK(cmd->isChecked(f.ctx));
    f.registry.detachAll();
    CHECK(f.ctx.activeTool() == nullptr);
}

void picking() {
    Fixture f;
    const MeshData cube = MeshData::cube();
    MeshLookup meshes = [&](MeshHandle h) { return h.id == 1 ? &cube : nullptr; };

    Entity near = f.scene.createEntity("Near");
    near.transform().position = {0, 0, -5};
    near.add<MeshComponent>(MeshHandle{1});
    Entity far = f.scene.createEntity("Far");
    far.transform().position = {0, 0, -10};
    far.add<MeshComponent>(MeshHandle{1});
    Entity lamp = f.scene.createEntity("Lamp"); // no mesh: picked as a small sphere
    lamp.transform().position = {3, 0, -5};

    auto hit = pick(f.scene, meshes, {0, 0, 0}, {0, 0, -1});
    CHECK(hit && hit->entity == near && std::abs(hit->distance - 4.5f) < 1e-4f && hit->normal.z > 0.99f);
    PickOptions skipNear;
    skipNear.ignore = [&](Entity e) { return e == near; };
    hit = pick(f.scene, meshes, {0, 0, 0}, {0, 0, -1}, skipNear);
    CHECK(hit && hit->entity == far);
    hit = pick(f.scene, meshes, {3, 0, 0}, {0, 0, -1});
    CHECK(hit && hit->entity == lamp && std::abs(hit->distance - 4.7f) < 1e-4f);
    PickOptions noMarkers;
    noMarkers.markerRadius = 0.0f;
    CHECK(!pick(f.scene, meshes, {3, 0, 0}, {0, 0, -1}, noMarkers));
    CHECK(!pick(f.scene, meshes, {0, 0, 0}, {0, 1, 0}));
}

// Picking what the image shows in a circular world of 48 m: copies across a seam (per triangle,
// split, crop) and in further laps; each copy picks its entity.
void pickingWrapCopies() {
    Fixture f;
    f.scene.setWorldSize(WorldSize::cube(48.0));
    f.scene.activateWorld();
    const MeshData cube = MeshData::cube();
    // Two quads facing +Z across the X seam (24 m from a camera at the origin): x 20..23 and 25..28.
    MeshData bar;
    for (f32 x0 : {20.0f, 25.0f}) {
        const u32 base = static_cast<u32>(bar.vertices.size());
        for (glm::vec2 c : {glm::vec2(0, -1), glm::vec2(3, -1), glm::vec2(3, 1), glm::vec2(0, 1)}) {
            Vertex v;
            v.position = {x0 + c.x, c.y, 0.0f};
            v.normal = {0, 0, 1};
            bar.vertices.push_back(v);
        }
        for (u32 i : {0u, 1u, 2u, 0u, 2u, 3u}) bar.indices.push_back(base + i);
    }
    MeshLookup meshes = [&](MeshHandle h) { return h.id == 1 ? &cube : h.id == 2 ? &bar : nullptr; };

    Entity box = f.scene.createEntity("Box");
    box.transform().position = {2, 0, -5};
    box.add<MeshComponent>(MeshHandle{1});
    Entity across = f.scene.createEntity("Across");
    across.transform().position = {0, 0, -5};
    across.add<MeshComponent>(MeshHandle{2});

    PickView view;
    view.camera = CameraData::relativeLookAt(GlobalPosition(), {0, 0, -1}, 1.2f, 1.0f, 0.1f, 300.0f);
    view.wrap.repeatAxes = {true, false, true};
    PickOptions options;
    options.view = view;
    auto pickAt = [&](const GlobalPosition& from, glm::vec3 to, PickOptions o) {
        return pick(f.scene, meshes, from, to - (from - GlobalPosition()).toVec3(), o);
    };
    const GlobalPosition eye;

    // Per object: the bar whole at its copy, the box once (no further laps).
    options.view->wrap.mode = WrapShift::Object;
    CHECK(pickAt(eye, {26.5f, 0, -5}, options) && pickAt(eye, {26.5f, 0, -5}, options)->entity == across);
    CHECK(!pickAt(eye, {-21.5f, 0, -5}, options));
    CHECK(!pickAt(eye, {2, 0, -53}, options)); // the box one lap further is not drawn

    // Further laps: the box one lap behind (z −53) is drawn and picked; behind the near one, the
    // ray passes by it.
    options.view->wrap.repeat = 1;
    auto far = pickAt(eye, {2, 0, -53}, options);
    CHECK(far && far->entity == box && std::abs(far->distance - 52.5f * std::sqrt(4.0f + 53.0f * 53.0f) / 53.0f) < 1e-2f);
    CHECK(far && std::abs(far->point.toMeters().z - -4.5) < 0.05); // the world point: −52.5 m is −4.5 m around the world
    options.view->wrap.repeat = 0;

    // Per triangle: the quad past the seam is drawn one lap over (x −23..−20), not where it was.
    options.view->wrap.mode = WrapShift::Triangle;
    auto moved = pickAt(eye, {-21.5f, 0, -5}, options);
    CHECK(moved && moved->entity == across && std::abs(moved->point.toMeters().x - -21.5) < 1e-3);
    CHECK(!pickAt(eye, {26.5f, 0, -5}, options));
    CHECK(pickAt(eye, {21.5f, 0, -5}, options) && pickAt(eye, {21.5f, 0, -5}, options)->entity == across);

    // Split: the copy one lap over is cut at the seam; past the seam nothing is drawn.
    options.view->wrap.mode = WrapShift::Split;
    CHECK(pickAt(eye, {-21.5f, 0, -5}, options) && pickAt(eye, {-21.5f, 0, -5}, options)->entity == across);
    CHECK(pickAt(eye, {21.5f, 0, -5}, options) && !pickAt(eye, {26.5f, 0, -5}, options));

    // Crop to the world's lap (−24..24), the camera at x = 20: what sticks out past x = 24 is not
    // drawn, even though it is the camera's side.
    const GlobalPosition right(20.0, 0.0, 0.0);
    options.view->camera = CameraData::relativeLookAt(right, {0, 0, -1}, 1.2f, 1.0f, 0.1f, 300.0f);
    options.view->wrap.mode = WrapShift::Crop;
    options.view->wrap.crop = WrapCrop::World;
    CHECK(!pickAt(right, {26.5f, 0, -5}, options) && pickAt(right, {21.5f, 0, -5}, options).has_value());
    options.view->wrap.mode = WrapShift::Object; // whole, as before
    CHECK(pickAt(right, {26.5f, 0, -5}, options).has_value());
    WorldSize::setActive({});
}

// Picking finds a falling body where it is drawn (between its last two physics steps), not at
// its simulated pose: with and without the image.
void pickingDrawnPose() {
    Fixture f;
    const MeshData cube = MeshData::cube();
    MeshLookup meshes = [&](MeshHandle h) { return h.id == 1 ? &cube : nullptr; };
    Entity ball = f.scene.createEntity("Ball");
    ball.transform().position = {0.0, 20.0, 0.0};
    ball.add<MeshComponent>(MeshHandle{1});
    ball.add<RigidBodyComponent>();
    ball.add<SphereColliderComponent>();
    f.scene.startSimulation();
    for (int i = 0; i < 30; ++i) f.scene.update(Duration::perSecond(60));
    f.scene.update(Duration::perSecond(120)); // half a step: drawn halfway between the last two
    const f64 drawnY = f.scene.renderTransform(ball).position.toMeters().y;
    const f64 simulatedY = ball.transform().position.toMeters().y;
    CHECK(drawnY - simulatedY > 0.03);
    PickOptions plain;
    plain.markerRadius = 0.0f;
    PickOptions image = plain;
    image.view = PickView{CameraData::relativeLookAt(GlobalPosition(-10.0, drawnY, 0.0), {1, 0, 0}, 1.2f, 1.0f, 0.1f, 300.0f), {}};
    // A ray across the top of the cube as drawn: above where the simulation has it.
    const f64 y = simulatedY + 0.5 + (drawnY - simulatedY) / 2.0;
    for (const PickOptions& o : {plain, image}) {
        auto hit = pick(f.scene, meshes, GlobalPosition(-10.0, y, 0.0), {1, 0, 0}, o);
        CHECK(hit && hit->entity == ball);
        CHECK(!pick(f.scene, meshes, GlobalPosition(-10.0, drawnY + 0.52, 0.0), {1, 0, 0}, o));
    }
    f.scene.stopSimulation();
}

void signals() {
    Signal<int> s;
    int sum = 0;
    u32 a = s.connect([&](int v) { sum += v; });
    u32 b = 0;
    b = s.connect([&](int v) {
        sum += 10 * v;
        s.disconnect(b); // disconnecting itself during emit is safe
    });
    s.emit(1);
    CHECK(sum == 11 && s.size() == 1);
    s.emit(1);
    CHECK(sum == 12);
    s.disconnect(a);
    s.emit(1);
    CHECK(sum == 12 && s.size() == 0);
}

void assets() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "nova_editor_assets_test";
    fs::remove_all(root);
    Fixture f;
    f.ctx.assets().setRoot(root);

    // Prefab from the "selection", then placed through the context (one undo step, selected).
    Entity a = f.scene.createEntity("Pillar");
    a.transform().position = {4, 0, 0};
    Entity b = f.scene.createEntity("Cap");
    b.transform().position = {4, 3, 0};
    auto guid = f.ctx.assets().createPrefab({a, b}, "pillar");
    CHECK(guid.has_value());
    if (!guid) return;
    const size_t before = f.ctx.undoStack().actions().size();
    auto placed = f.ctx.instantiateAsset(*guid, {0, 0, -2});
    CHECK(placed.size() == 2 && f.ctx.selection().size() == 2 && f.ctx.isSelected(placed[1]));
    CHECK(f.ctx.undoStack().actions().size() == before + 1);
    CHECK(f.ctx.undoStack().actions().back().name == "Add pillar.prefab.json");
    const u64 capUuid = placed.size() == 2 ? placed[1].uuid() : 0;
    CHECK(f.scene.findEntityByUuid(capUuid).transform().position == glm::vec3(0, 3, -2));
    f.ctx.undo();
    CHECK(!f.scene.findEntityByUuid(capUuid).valid());
    f.ctx.redo();
    CHECK(f.scene.findEntityByUuid(capUuid).valid());

    // The adjust callback runs inside the same undo step.
    auto lifted = f.ctx.instantiateAsset(*guid, {}, [](std::vector<Entity>& es) {
        for (Entity e : es) e.transform().position += glm::vec3(0.0f, 10.0f, 0.0f);
    });
    CHECK(lifted.size() == 2 && lifted[0].transform().position.toMeters().y == 10.0f);
    CHECK(f.ctx.undoStack().actions().size() == before + 2);
    CHECK(f.ctx.instantiateAsset(12345, {}).empty());

    // Asset actions: type-specific first, then "*"; same type + label replaces.
    int runs = 0;
    f.registry.assetAction("*", "Copy", [&](EditorContext&, const AssetRecord&) { runs += 100; });
    f.registry.assetAction("Prefab", "Place", [&](EditorContext&, const AssetRecord&) { runs += 1; });
    f.registry.assetAction("Prefab", "Place", [&](EditorContext&, const AssetRecord&) { runs += 2; });
    auto actions = f.registry.assetActions("Prefab");
    CHECK(actions.size() == 2 && actions[0]->label == "Place" && actions[1]->label == "Copy");
    actions[0]->run(f.ctx, *f.ctx.assets().find(*guid));
    CHECK(runs == 2);
    CHECK(f.registry.assetActions("Texture").size() == 1);
    CHECK(f.registry.removeAssetAction("Prefab", "Place") && !f.registry.removeAssetAction("Prefab", "Place"));

    // Scenes saved inside the asset folder become assets.
    CHECK(f.ctx.saveScene(root / "levels" / "one.scene.json"));
    const AssetRecord* scene = f.ctx.assets().findByPath("levels/one.scene.json");
    CHECK(scene && scene->type == "Scene");
    fs::remove_all(root);
}

#if defined(NOVA_TEST_MODULE_V1) && defined(NOVA_TEST_MODULE_V2)
void hotReload() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "nova_hot_reload_test";
    fs::remove_all(dir);
    fs::create_directories(dir / "assets");
    std::ofstream(dir / "assets" / "notes.testdata") << "x";
    const fs::path game = dir / "TestGame.dll"; // "the game's build output", rewritten by "rebuilds"
    fs::copy_file(NOVA_TEST_MODULE_V1, game);

    Fixture f;
    f.registry.attachAll(); // like the running editor: panels attach as they are registered
    f.ctx.assets().setRoot(dir / "assets");
    GameModuleHost host(f.ctx, f.registry);
    auto call = [&](const char* fn) {
        auto p = reinterpret_cast<int (*)()>(host.symbol(fn));
        return p ? p() : -1;
    };
    auto countCommands = [&](const char* id) {
        return std::count_if(f.registry.commands().begin(), f.registry.commands().end(),
                             [&](const Command& c) { return c.id == id; });
    };
    auto hasEditor = [&](const char* name) {
        return std::any_of(f.registry.componentEditors().begin(), f.registry.componentEditors().end(),
                           [&](const ComponentEditor& e) { return e.name == name; });
    };
    auto assetPayload = [&]() -> std::string {
        const AssetRecord* r = f.ctx.assets().findByPath("notes.testdata");
        const AssetData* d = r ? f.ctx.assets().load(r->guid) : nullptr;
        return d && d->as<std::string>() ? *d->as<std::string>() : std::string("<none>");
    };

    std::string error;
    CHECK(!host.load(dir / "missing.dll", &error) && !error.empty() && !host.isLoaded());
    error.clear();
    CHECK(host.load(game, &error));
    CHECK(error.empty() && host.isLoaded() && call("testModuleVersion") == 1);

    // Everything the module registered is tagged with its id.
    const reflect::TypeInfo* spin = reflect::types().find("Spin");
    CHECK(spin && spin->module == host.moduleId() && spin->fields.size() == 2);
    CHECK(f.registry.findPanel("Test Panel") && call("testModulePanelsAttached") == 1);
    CHECK(countCommands("Test/Version") == 1 && f.registry.findCommand("Test/Version")->order == 1);
    CHECK(hasEditor("Spin") && hasEditor("Script: Waver"));
    CHECK(f.registry.assetActions("TestData").size() == 1);
    CHECK(assetPayload() == "v1");
    if (!spin) return;

    // A scene using the module's component and script, a selection and some history.
    Entity e = f.scene.createEntity("Spinner");
    spin->add(e);
    spin->field("speed")->as<float>(spin->get(e)) = 7.0f;
    const reflect::TypeInfo* waver = reflect::types().find("Waver");
    e.attachScript(waver->createScript());
    waver->field("height")->as<float>(e.get<ScriptComponent>().scripts[0].get()) = 2.0f;
    const u64 uuid = e.uuid();
    f.ctx.recordCreation("Create Other", [&] { f.scene.createEntity("Other"); });
    f.ctx.select(e);
    CHECK(f.ctx.undoStack().canUndo());

    // "Rebuild": the new code adds a field; the scene and the selection survive.
    fs::copy_file(NOVA_TEST_MODULE_V2, game, fs::copy_options::overwrite_existing);
    CHECK(host.reload(&error));
    CHECK(call("testModuleVersion") == 2 && host.reloadCount() == 1);
    spin = reflect::types().find("Spin");
    CHECK(spin && spin->fields.size() == 3 && spin->module == host.moduleId());
    Entity back = f.scene.findEntityByUuid(uuid);
    CHECK(back.valid() && f.ctx.selected() == back);
    if (spin && back.valid() && spin->has(back)) {
        CHECK(spin->field("speed")->as<float>(spin->get(back)) == 7.0f);
        CHECK(spin->field("bonus")->as<float>(spin->get(back)) == 3.0f); // new field: default value
    } else {
        CHECK(!"Spin component lost in the reload");
    }
    CHECK(f.scene.findEntity("Other").valid());
    CHECK(!f.ctx.undoStack().canUndo()); // history may reference unloaded code: cleared
    CHECK(countCommands("Test/Version") == 1 && f.registry.findCommand("Test/Version")->order == 2);
    CHECK(f.registry.findPanel("Test Panel") && call("testModulePanelsAttached") == 1);
    CHECK(hasEditor("Spin") && f.registry.assetActions("TestData").size() == 1);
    CHECK(assetPayload() == "v2"); // the new importer loaded it again
    // The restored script runs the new code (v2 moves to height * 2).
    f.scene.update(0.016f);
    CHECK(std::abs(back.transform().position.toMeters().y - 4.0f) < 1e-5f);

    // A broken build keeps the previous code and the scene.
    std::ofstream(game, std::ios::binary | std::ios::trunc) << "not a dll";
    error.clear();
    CHECK(!host.reload(&error) && !error.empty());
    CHECK(host.isLoaded() && call("testModuleVersion") == 2);
    back = f.scene.findEntityByUuid(uuid);
    CHECK(back.valid() && reflect::types().find("Spin") && reflect::types().find("Spin")->has(back));

    // Watching: a changed DLL is reloaded by update() once the file is stable.
    fs::copy_file(NOVA_TEST_MODULE_V1, game, fs::copy_options::overwrite_existing);
    fs::last_write_time(game, fs::file_time_type::clock::now());
    host.update(); // sees the change, waits for the linker
    CHECK(call("testModuleVersion") == 2);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    host.update();
    CHECK(call("testModuleVersion") == 1 && host.reloadCount() == 2);
    CHECK(reflect::types().find("Spin") && reflect::types().find("Spin")->fields.size() == 2);

    // Unloading removes every registration; entities stay without the module's components.
    host.unload();
    CHECK(!host.isLoaded() && !reflect::types().find("Spin") && !reflect::types().find("Waver"));
    CHECK(!f.registry.findPanel("Test Panel") && countCommands("Test/Version") == 0);
    CHECK(!hasEditor("Spin") && f.registry.assetActions("TestData").empty());
    CHECK(!f.ctx.assets().findByPath("notes.testdata")); // no importer for it any more
    back = f.scene.findEntityByUuid(uuid);
    CHECK(back.valid() && !back.has<ScriptComponent>());

    f.registry.detachAll();
    fs::remove_all(dir);
}
#endif

} // namespace

void worldSeam() {
    // The world is a 16 km torus: across the seam the editor sees one continuous world. A camera at
    // +8 191.5 m looking +X picks and renders a box that sits at −8 191.5 m, one meter ahead.
    Fixture f;
    const f64 seam = (WorldSpace::kDefaultSize / 2);
    const MeshData cube = MeshData::cube();
    MeshLookup meshes = [&](MeshHandle h) { return h.id == 1 ? &cube : nullptr; };
    Entity across = f.scene.createEntity("Across");
    across.transform().position = {-seam + 0.5, 0.0, 0.0};
    across.add<MeshComponent>(MeshHandle{1});
    const GlobalPosition eye(seam - 0.5, 0.0, 0.0);
    auto hit = pick(f.scene, meshes, eye, {1, 0, 0});
    CHECK(hit && hit->entity == across);
    if (hit) CHECK(std::abs(hit->distance - 0.5f) < 1e-4f); // the cube's near face, 0.5 m away
    const CameraData cam = CameraData::relativeLookAt(eye, {1, 0, 0}, 1.0f, 1.0f, 0.1f, 100.0f);
    RenderScene rs;
    f.scene.buildRenderScene(rs, 1.0f, &cam);
    bool found = false;
    for (const DrawItem& d : rs.draws)
        if (std::abs(d.transform[3].x - 1.0f) < 1e-4f) found = true; // drawn 1 m ahead, not 16 km behind
    CHECK(found);
    // Flying through the seam keeps the camera continuous.
    f.ctx.camera().position = eye;
    f.ctx.camera().position += glm::vec3(1.0f, 0.0f, 0.0f);
    CHECK(f.ctx.camera().position == GlobalPosition(-seam + 0.5, 0.0, 0.0));
}

void hierarchyEditing() {
    Fixture f;
    Entity car = f.scene.createEntity("Car");
    Entity wheel = f.scene.createEntity("Wheel");
    wheel.transform().position = {2, 0, 0};
    const u64 carId = car.uuid(), wheelId = wheel.uuid();

    // Parenting as an edit: one undo step, the pose in the world kept.
    f.ctx.edit("Parent Wheel to Car", {wheel}, [&] { f.scene.setParent(wheel, car); });
    CHECK(wheel.parent() == car);
    f.ctx.undo();
    CHECK(!wheel.parent().valid() && wheel.transform().position == glm::vec3(2, 0, 0));
    f.ctx.redo();
    CHECK(wheel.parent() == car);

    // The selection's roots: a selected child of a selected parent goes with it.
    f.ctx.setSelection({wheel, car});
    CHECK(f.ctx.selectionRoots().size() == 1 && f.ctx.selectionRoots()[0] == car);

    // Deleting the parent deletes the child; undo brings both back, still linked.
    f.ctx.destroyEntities("Delete Car", {car});
    CHECK(!f.scene.findEntityByUuid(carId).valid() && !f.scene.findEntityByUuid(wheelId).valid());
    f.ctx.undo();
    Entity car2 = f.scene.findEntityByUuid(carId), wheel2 = f.scene.findEntityByUuid(wheelId);
    CHECK(car2.valid() && wheel2.valid() && wheel2.parent() == car2);

    // Duplicating the selection's roots (as Edit/Duplicate does) copies the tree once, even with
    // the child selected too.
    f.ctx.setSelection({car2, wheel2});
    f.ctx.recordCreation("Duplicate", [&] {
        for (Entity e : f.ctx.selectionRoots()) duplicateEntity(e);
    });
    CHECK(f.scene.registry().view<IdComponent>().size() == 4);
    f.ctx.undo();
    CHECK(f.scene.registry().view<IdComponent>().size() == 2);
}

void pickingSkinned() {
    // A plate bound to a bone (bind pose: x from −0.5 to 0.5, y from 1 to 2, facing +Z). The bone
    // moves 5 m along X: clicks find the plate where it is drawn, not where the bind pose had it.
    MeshData plate;
    for (glm::vec2 c : {glm::vec2(-0.5f, 1.0f), glm::vec2(0.5f, 1.0f), glm::vec2(0.5f, 2.0f), glm::vec2(-0.5f, 2.0f)}) {
        Vertex v;
        v.position = {c.x, c.y, 0.0f};
        v.normal = {0, 0, 1};
        plate.vertices.push_back(v);
        plate.skin.push_back(SkinVertex{}); // all on joint 0
    }
    plate.indices = {0, 1, 2, 0, 2, 3};
    MeshLookup meshes = [&](MeshHandle h) { return h.id == 1 ? &plate : nullptr; };

    Fixture f;
    Entity rig = f.scene.createEntity("Rig");
    Entity bone = f.scene.createEntity("Bone");
    bone.setParent(rig);
    Entity body = f.scene.createEntity("Body");
    body.add<MeshComponent>(MeshHandle{1});
    body.setParent(rig);
    auto skin = std::make_shared<SkinData>();
    skin->joints = {"Bone"};
    skin->inverseBind = {glm::mat4(1.0f)};
    auto& sc = body.add<SkinComponent>();
    sc.root = Scene::refOf(rig);
    sc.data = skin;
    PickOptions noMarkers;
    noMarkers.markerRadius = 0.0f;

    auto hits = [&](f64 x) {
        auto hit = pick(f.scene, meshes, GlobalPosition(x, 1.5, 10.0), {0, 0, -1}, noMarkers);
        return hit && hit->entity == body;
    };
    CHECK(hits(0.0) && !hits(5.0)); // the bind pose
    bone.transform().position = {5, 0, 0};
    CHECK(hits(5.0) && !hits(0.0)); // where it is drawn now
    // Picked in the image: the draw list's joints, the same pose.
    auto hitsInImage = [&](f64 x) {
        PickOptions o = noMarkers;
        PickView view;
        view.camera = CameraData::relativeLookAt(GlobalPosition(x, 1.5, 10.0), {0, 0, -1}, 1.2f, 1.0f, 0.1f, 300.0f);
        o.view = view;
        auto hit = pick(f.scene, meshes, GlobalPosition(x, 1.5, 10.0), {0, 0, -1}, o);
        return hit && hit->entity == body;
    };
    CHECK(hitsInImage(5.0) && !hitsInImage(0.0));
    PickOptions ignoreBody = noMarkers;
    ignoreBody.ignore = [&](Entity e) { return e == body; };
    ignoreBody.view = PickView{CameraData::relativeLookAt(GlobalPosition(5.0, 1.5, 10.0), {0, 0, -1}, 1.2f, 1.0f, 0.1f, 300.0f), {}};
    auto ignored = pick(f.scene, meshes, GlobalPosition(5.0, 1.5, 10.0), {0, 0, -1}, ignoreBody);
    CHECK(!ignored || ignored->entity != body); // ignored in the image too
    std::vector<glm::mat4> joints;
    CHECK(f.scene.skinPose(body, joints) && joints.size() == 1);
    const MeshData posed = plate.posed(joints);
    CHECK(posed.skin.empty() && glm::length(posed.vertices[0].position - glm::vec3(4.5f, 1.0f, 0.0f)) < 1e-5f);
    CHECK(!f.scene.skinPose(rig, joints)); // not skinned
}

int main() {
    Log::init();
    Log::core().set_level(spdlog::level::warn);
    const std::vector<std::pair<const char*, std::function<void()>>> tests = {
        {"key chord parsing", keyChordParsing},
        {"menu path splitting", menuPathSplitting},
        {"commands", commands},
        {"panels", panels},
        {"component editors", componentEditors},
        {"plugins", plugins},
        {"selection", selection},
        {"play / pause / stop", playPauseStop},
        {"stop restores the whole scene", stopRestoresWholeScene},
        {"scene files (new / save / open)", sceneFiles},
        {"reflected inspectors and field drawers", reflectedInspectors},
        {"undo stack", undoStack},
        {"undo transactions (edit / create / destroy)", transactions},
        {"automatic undo tracking", automaticTracking},
        {"automatic undo tracking: large selections", trackingManyEntities},
        {"multi-selection", multiSelection},
        {"hierarchy (parent as an edit, delete and duplicate trees)", hierarchyEditing},
        {"tools", tools},
        {"picking", picking},
        {"picking skinned meshes in their current pose", pickingSkinned},
        {"picking the copies a circular world draws (seams, laps, cut)", pickingWrapCopies},
        {"picking a body where it is drawn between physics steps", pickingDrawnPose},
        {"world: the torus seam is continuous (pick, render, camera)", worldSeam},
        {"signals", signals},
        {"assets (prefabs, instantiate + undo, actions)", assets},
#if defined(NOVA_TEST_MODULE_V1) && defined(NOVA_TEST_MODULE_V2)
        {"game module hot reload", hotReload},
#endif
    };
    for (auto& [name, fn] : tests) {
        int before = g_failures;
        fn();
        std::printf("[%s] %s\n", g_failures == before ? " OK " : "FAIL", name);
    }
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    Log::shutdown();
    return g_failures == 0 ? 0 : 1;
}

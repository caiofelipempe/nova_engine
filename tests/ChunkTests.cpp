// Streaming of a large world by chunks (nova/scene/Chunks.h): the grid, loading nearest first with a
// budget, hysteresis on borders, unloading after a delay, streamed entities, dormant physics, and
// chunks prepared on loader threads.
// Run: ctest --preset ... or NovaChunkTests.exe
#include <nova/Nova.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace nova;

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

ChunkSettings streaming() {
    ChunkSettings s;
    s.enabled = true;
    return s;
}

// What the source was asked to do, in order.
struct SourceLog {
    std::vector<ChunkCoord> loads, unloads;
    ChunkSource source() {
        return {[this](Scene&, const ChunkCoord& c) { loads.push_back(c); },
                [this](Scene&, const ChunkCoord& c) { unloads.push_back(c); }};
    }
};

void runUntilLoaded(Scene& scene, int frames = 40) {
    for (int i = 0; i < frames; ++i) scene.update(Duration::perSecond(60));
}

void grid() {
    Scene scene("grid");
    scene.setChunkStreaming(streaming()); // 256 m, X and Z
    CHECK(scene.chunkOf(GlobalPosition(0.0, 0.0, 0.0)) == (ChunkCoord{0, 0, 0}));
    CHECK(scene.chunkOf(GlobalPosition(255.999, 900.0, 0.0)) == (ChunkCoord{0, 0, 0})); // Y is not cut
    CHECK(scene.chunkOf(GlobalPosition(256.0, 0.0, -0.001)) == (ChunkCoord{1, 0, -1}));
    CHECK(scene.chunkOf(GlobalPosition(-8192.0, 0.0, 8191.9)) == (ChunkCoord{-32, 0, 31})); // the 16 km world: 64 a side
    ChunkSettings x = streaming();
    x.axes = {true, false, false};
    scene.setChunkStreaming(x);
    CHECK(scene.chunkOf(GlobalPosition(-600.0, 300.0, 700.0)) == (ChunkCoord{-3, 0, 0}));
    ChunkSettings xyz = streaming();
    xyz.axes = {true, true, true};
    xyz.size = 100.0f;
    scene.setChunkStreaming(xyz);
    CHECK(scene.chunkOf(GlobalPosition(250.0, -50.0, 99.0)) == (ChunkCoord{2, -1, 0}));
}

void loading() {
    Scene scene("load");
    SourceLog log;
    scene.setChunkSource(log.source());
    scene.setChunkStreaming(streaming()); // 5×5 loaded, 2 a frame
    scene.setPhysicsFocus(GlobalPosition(100.0, 0.0, 100.0));
    scene.update(Duration::perSecond(60));
    CHECK(log.loads.size() == 2);                              // the budget
    CHECK(!log.loads.empty() && log.loads[0] == (ChunkCoord{0, 0, 0})); // nearest first: the focus chunk
    runUntilLoaded(scene);
    CHECK(log.loads.size() == 25 && scene.loadedChunks().size() == 25 && log.unloads.empty());
    bool square = true; // exactly the 5×5 around the focus chunk
    for (i64 x = -2; x <= 2; ++x)
        for (i64 z = -2; z <= 2; ++z) square &= scene.isChunkLoaded({x, 0, z});
    CHECK(square);
    // Nearest first all the way: distances never decrease along the loads.
    bool ordered = true;
    for (size_t i = 1; i < log.loads.size(); ++i) {
        auto d2 = [](const ChunkCoord& c) { return c.x * c.x + c.z * c.z; };
        ordered &= d2(log.loads[i - 1]) <= d2(log.loads[i]);
    }
    CHECK(ordered);

    // The axes chosen: X only gives a row, all three a cube.
    for (auto [axes, count] : {std::pair{std::array<bool, 3>{true, false, false}, size_t(5)},
                               std::pair{std::array<bool, 3>{true, true, true}, size_t(125)}}) {
        Scene s("axes");
        SourceLog l;
        s.setChunkSource(l.source());
        ChunkSettings c = streaming();
        c.axes = axes;
        c.loadsPerFrame = 0; // no limit
        s.setChunkStreaming(c);
        s.update(Duration::perSecond(60));
        CHECK(l.loads.size() == count);
    }
}

void seam() {
    // Near the seam of the 16 km world, the rings go around it: x = 31 is next to x = −32.
    Scene scene("seam");
    SourceLog log;
    scene.setChunkSource(log.source());
    scene.setChunkStreaming(streaming());
    scene.setPhysicsFocus(GlobalPosition(8100.0, 0.0, 0.0)); // chunk 31
    runUntilLoaded(scene);
    CHECK(scene.focusChunk() == (ChunkCoord{31, 0, 0}));
    CHECK(scene.isChunkLoaded({-32, 0, 0}) && scene.isChunkLoaded({-31, 0, 0}) && scene.isChunkLoaded({29, 0, 0}));
    CHECK(!scene.isChunkLoaded({-30, 0, 0}) && scene.loadedChunks().size() == 25);
}

void hysteresis() {
    Scene scene("border");
    SourceLog log;
    scene.setChunkSource(log.source());
    scene.setChunkStreaming(streaming());
    scene.setPhysicsFocus(GlobalPosition(250.0, 0.0, 100.0));
    runUntilLoaded(scene);
    const size_t loaded = log.loads.size();
    // Back and forth over the border at x = 256, within 1/8 of a chunk (32 m): nothing changes.
    for (int i = 0; i < 60; ++i) {
        scene.setPhysicsFocus(GlobalPosition(i % 2 ? 280.0 : 240.0, 0.0, 100.0));
        scene.update(Duration::perSecond(10));
    }
    CHECK(scene.focusChunk() == (ChunkCoord{0, 0, 0}) && log.loads.size() == loaded && log.unloads.empty());
    // Past the margin: the focus chunk moves and one column comes in.
    scene.setPhysicsFocus(GlobalPosition(300.0, 0.0, 100.0));
    runUntilLoaded(scene);
    CHECK(scene.focusChunk() == (ChunkCoord{1, 0, 0}) && log.loads.size() == loaded + 5);
    // And back within the margin of the new chunk: still nothing.
    for (int i = 0; i < 60; ++i) {
        scene.setPhysicsFocus(GlobalPosition(i % 2 ? 240.0 : 270.0, 0.0, 100.0));
        scene.update(Duration::perSecond(10));
    }
    CHECK(scene.focusChunk() == (ChunkCoord{1, 0, 0}) && log.loads.size() == loaded + 5 && log.unloads.empty());
}

void unloading() {
    Scene scene("unload");
    SourceLog log;
    bool sawEntity = false;
    ChunkSource source = log.source();
    const auto unload = source.unload;
    source.unload = [&](Scene& s, const ChunkCoord& c) {
        unload(s, c);
        if (c == ChunkCoord{0, 0, 0}) sawEntity = s.findEntity("Rock").valid(); // still there to save
    };
    scene.setChunkSource(source);
    scene.setChunkStreaming(streaming()); // kept up to 7×7, unloaded 2 s after
    scene.setPhysicsFocus(GlobalPosition(10.0, 0.0, 10.0));
    runUntilLoaded(scene);
    Entity rock = scene.createEntity("Rock");
    rock.transform().position = {20.0, 0.0, 20.0};
    rock.add<StreamedComponent>();
    Entity carried = scene.createEntity("Carried");
    carried.transform().position = {30.0, 0.0, 20.0};
    carried.add<StreamedComponent>().unload = false;
    Entity player = scene.createEntity("Player"); // not streamed
    player.transform().position = {40.0, 0.0, 20.0};

    // Far away: chunk 0 is 8 chunks behind, out of the kept ring; unloaded only after 2 s.
    scene.setPhysicsFocus(GlobalPosition(2100.0, 0.0, 10.0));
    for (int i = 0; i < 3; ++i) scene.update(Duration::milliseconds(500));
    CHECK(scene.isChunkLoaded({0, 0, 0}) && rock.valid());
    scene.update(Duration::milliseconds(500));
    CHECK(!scene.isChunkLoaded({0, 0, 0}) && !rock.valid() && sawEntity);
    CHECK(carried.valid() && player.valid()); // kept loaded / not streamed
    CHECK(std::count(log.unloads.begin(), log.unloads.end(), ChunkCoord{0, 0, 0}) == 1);

    // A streamed entity that wandered into a chunk that is not loaded, beyond the kept ring: gone.
    Entity stray = scene.createEntity("Stray");
    stray.transform().position = {-3000.0, 0.0, 0.0};
    stray.add<StreamedComponent>();
    scene.update(Duration::perSecond(60));
    CHECK(!stray.valid());
}

void dormancy() {
    Scene scene("dormant");
    PhysicsSettings ps;
    ps.gravity = {0.0, -9.81, 0.0};
    scene.setPhysicsSettings(ps);
    scene.setChunkStreaming(streaming()); // physics in the 3×3 around the focus
    scene.setPhysicsFocus(GlobalPosition(0.0, 0.0, 0.0));
    Entity nearBox = scene.createEntity("Near");
    nearBox.transform().position = {10.0, 5.0, 0.0};
    nearBox.add<RigidBodyComponent>();
    Entity farBox = scene.createEntity("Far");
    farBox.transform().position = {2000.0, 5.0, 0.0};
    farBox.transform().setEulerDegrees({10, 20, 30});
    auto& rb = farBox.add<RigidBodyComponent>();
    rb.linearDamping = 0;
    rb.angularDamping = 0;
    rb.gravityFactor = 0;
    scene.startSimulation();
    for (int i = 0; i < 30; ++i) scene.update(Duration::perSecond(60));
    // The far one is out of the physics engine, exactly where it was; the near one falls.
    const TransformComponent kept = farBox.transform();
    CHECK(scene.isDormant(farBox) && !scene.isDormant(nearBox) && scene.physicsBodyCount() == 1);
    CHECK(nearBox.transform().position.toMeters().y < 5.0);
    // Velocities set while dormant are kept and applied when it wakes.
    const SpeedVec v = SpeedVec(1.5, 0.0, -0.75);
    const AngleSpeedVec w = AngleSpeedVec(0.0, 0.5, 0.0); // rad/s
    scene.setLinearVelocity(farBox, v);
    scene.setAngularVelocity(farBox, w);
    for (int i = 0; i < 30; ++i) scene.update(Duration::perSecond(60));
    CHECK(farBox.transform().position == kept.position && farBox.transform().rotation == kept.rotation);
    CHECK(scene.linearVelocity(farBox) == v && scene.angularVelocity(farBox) == w);
    // The focus comes near: it is back, with its pose and velocities, and moves on.
    scene.setPhysicsFocus(GlobalPosition(1990.0, 0.0, 0.0));
    scene.update(Duration::perSecond(60));
    CHECK(!scene.isDormant(farBox) && scene.physicsBodyCount() == 1); // the near box left the ring in turn
    CHECK(glm::length(scene.linearVelocity(farBox).toDouble() - v.toDouble()) < 1e-4);
    CHECK(std::abs(scene.angularVelocity(farBox).y.radiansPerSecond() - 0.5) < 1e-4);
    CHECK(farBox.transform().position.toMeters().x > 2000.0); // moved by its velocity
    // The near box is the dormant one now, and streaming off wakes everything.
    CHECK(scene.isDormant(nearBox));
    ChunkSettings off;
    scene.setChunkStreaming(off);
    scene.update(Duration::perSecond(60));
    CHECK(!scene.isDormant(nearBox) && scene.physicsBodyCount() == 2);
}

void dormantCharactersAndJoints() {
    Scene scene("dormant2");
    scene.setChunkStreaming(streaming());
    scene.setPhysicsFocus(GlobalPosition(0.0, 0.0, 0.0));
    Entity ground = scene.createEntity("Ground");
    ground.transform().position = {1000.0, -0.5, 0.0};
    ground.transform().scale = {40, 1, 40};
    ground.add<RigidBodyComponent>(physics::BodyType::Static);
    Entity walker = scene.createEntity("Walker");
    walker.transform().position = {1000.0, 0.0, 0.0};
    walker.add<CharacterControllerComponent>().velocity = {1.0, 0.0, 0.0};
    Entity door = scene.createEntity("Door");
    door.transform().position = {1005.0, 1.0, 0.0};
    door.add<RigidBodyComponent>();
    auto& hinge = door.add<JointComponent>();
    hinge.type = physics::JointType::Hinge;
    scene.startSimulation();
    for (int i = 0; i < 10; ++i) scene.update(Duration::perSecond(60));
    // Far away: the character, the bodies and the joint are out of the engine, kept as they were.
    CHECK(scene.isDormant(walker) && scene.isDormant(door) && !walker.get<CharacterControllerComponent>().character);
    CHECK(!door.get<JointComponent>().joint && walker.transform().position == GlobalPosition(1000.0, 0.0, 0.0));
    // Near: all back; the joint is made again, and the character walks on.
    scene.setPhysicsFocus(GlobalPosition(1000.0, 0.0, 0.0));
    for (int i = 0; i < 30; ++i) scene.update(Duration::perSecond(60));
    CHECK(!scene.isDormant(walker) && walker.get<CharacterControllerComponent>().character);
    CHECK(door.get<JointComponent>().joint && walker.transform().position.toMeters().x > 1000.2);
}

void resetAndRegrid() {
    Scene scene("regrid");
    SourceLog log;
    std::vector<Entity> made;
    ChunkSource source = log.source();
    source.load = [&](Scene& s, const ChunkCoord& c) {
        log.loads.push_back(c);
        const f64 size = toDouble(s.chunkStreaming().size);
        Entity e = s.createEntity("Ground");
        e.transform().position = GlobalPosition((c.x + 0.5) * size, 0.0, (c.z + 0.5) * size);
        e.add<StreamedComponent>();
        made.push_back(e);
    };
    auto alive = [&] { return std::count_if(made.begin(), made.end(), [](Entity e) { return e.valid(); }); };
    scene.setChunkSource(source);
    scene.setChunkStreaming(streaming());
    scene.setPhysicsFocus(GlobalPosition(100.0, 0.0, 100.0));
    runUntilLoaded(scene);
    CHECK(scene.loadedChunks().size() == 25 && alive() == 25);

    // Cleared (a scene loaded again, the editor back from Play): the chunks load again.
    scene.clear();
    CHECK(scene.loadedChunks().empty() && alive() == 0);
    runUntilLoaded(scene);
    CHECK(scene.loadedChunks().size() == 25 && alive() == 25 && log.loads.size() == 50);

    // A new grid: the old chunks unload (the game saves them) and the new ones load.
    ChunkSettings half = streaming();
    half.size = 128.0;
    scene.setChunkStreaming(half);
    CHECK(log.unloads.size() == 25 && scene.loadedChunks().empty() && alive() == 0);
    runUntilLoaded(scene);
    CHECK(scene.loadedChunks().size() == 25 && alive() == 25 && scene.focusChunk() == (ChunkCoord{0, 0, 0}));
    // Another loaded-ring size is not a new grid: nothing unloads.
    ChunkSettings wider = half;
    wider.loadRadius = 3;
    scene.setChunkStreaming(wider);
    CHECK(log.unloads.size() == 25 && scene.loadedChunks().size() == 25);

    // Neighbors around the seam, as the scene records them (128 m chunks: −64 to 63 a side).
    CHECK(scene.neighborChunk({63, 0, 0}, 1, 0, 0) == (ChunkCoord{-64, 0, 0}));
    CHECK(scene.neighborChunk({-64, 0, 5}, -2, 0, 1) == (ChunkCoord{62, 0, 6}));
}

// A chunk's data as prepare makes it on a loader thread.
struct Ground {
    ChunkCoord coord;
    std::thread::id preparedOn;
};

// Updates until `done` or about 5 s; the loader threads get time between updates.
template <class Done> bool updateUntil(Scene& scene, Done done) {
    for (int i = 0; i < 5000 && !done(); ++i) {
        scene.update(Duration::perSecond(60));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}

void asyncLoading() {
    Scene scene("async");
    const std::thread::id main = std::this_thread::get_id();
    std::mutex mutex;
    std::vector<ChunkCoord> applied;
    bool preparedOffMain = true, appliedOnMain = true, dataMatches = true;
    scene.setChunkSource(ChunkSource::async<Ground>(
        [](const ChunkCoord& c) { return Ground{c, std::this_thread::get_id()}; },
        [&](Scene& s, const ChunkCoord& c, Ground& g) {
            preparedOffMain &= g.preparedOn != main;
            appliedOnMain &= std::this_thread::get_id() == main;
            dataMatches &= g.coord == c;
            applied.push_back(c);
            Entity e = s.createEntity("Ground");
            e.transform().position = GlobalPosition(c.x * 256.0 + 128.0, 0.0, c.z * 256.0 + 128.0);
            e.add<StreamedComponent>();
        }));
    ChunkSettings settings = streaming(); // 5×5, 2 a frame
    settings.loaderThreads = 2;
    scene.setChunkStreaming(settings);
    scene.setPhysicsFocus(GlobalPosition(100.0, 0.0, 100.0));
    scene.update(Duration::perSecond(60));
    CHECK(scene.loadingChunkCount() + scene.loadedChunks().size() == 25); // all asked for at once
    size_t most = 0, before = applied.size();
    const bool all = updateUntil(scene, [&] {
        most = std::max(most, applied.size() - before);
        before = applied.size();
        return scene.loadedChunks().size() == 25;
    });
    CHECK(all && applied.size() == 25 && scene.loadingChunkCount() == 0);
    CHECK(most <= 2); // the budget holds for applies too
    CHECK(preparedOffMain && appliedOnMain && dataMatches);
    CHECK(std::set<ChunkCoord>(applied.begin(), applied.end()).size() == 25);

    // Unloading works the same for chunks that were prepared.
    scene.setPhysicsFocus(GlobalPosition(5000.0, 0.0, 100.0));
    for (int i = 0; i < 4; ++i) scene.update(Duration::milliseconds(600));
    CHECK(!scene.isChunkLoaded({0, 0, 0}));
}

void asyncDropped() {
    // Chunks still being prepared when the focus moves away (beyond the kept ring) are dropped.
    Scene scene("dropped");
    std::atomic<bool> gate{false};
    std::atomic<int> prepared{0};
    std::vector<ChunkCoord> applied;
    scene.setChunkSource(ChunkSource::async<int>(
        [&](const ChunkCoord&) {
            while (!gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ++prepared;
            return 0;
        },
        [&](Scene&, const ChunkCoord& c, int&) { applied.push_back(c); }));
    scene.setChunkStreaming(streaming());
    scene.setPhysicsFocus(GlobalPosition(100.0, 0.0, 100.0));
    scene.update(Duration::perSecond(60));
    CHECK(scene.isChunkLoading({0, 0, 0}) && !scene.isChunkLoaded({0, 0, 0}));
    scene.setPhysicsFocus(GlobalPosition(5000.0, 0.0, 100.0)); // chunk 19: 0 to 2 are far behind
    scene.update(Duration::perSecond(60));
    CHECK(!scene.isChunkLoading({0, 0, 0}) && scene.loadingChunkCount() == 25);
    gate = true;
    updateUntil(scene, [&] { return scene.loadedChunks().size() == 25; });
    bool onlyNear = true;
    for (const ChunkCoord& c : applied) onlyNear &= std::abs(c.x - 19) <= 2 && std::abs(c.z) <= 2;
    CHECK(applied.size() == 25 && onlyNear && !scene.isChunkLoaded({0, 0, 0}));
    CHECK(prepared.load() <= 26); // at most the one that was running when the focus moved
}

void asyncFailure() {
    // What prepare throws leaves the chunk empty (loaded, nothing applied) and the others go on.
    Scene scene("throws");
    std::vector<ChunkCoord> applied;
    scene.setChunkSource(ChunkSource::async<int>(
        [](const ChunkCoord& c) {
            if (c == ChunkCoord{1, 0, 0}) throw std::runtime_error("bad file");
            return 1;
        },
        [&](Scene&, const ChunkCoord& c, int&) { applied.push_back(c); }));
    scene.setChunkStreaming(streaming());
    scene.setPhysicsFocus(GlobalPosition(100.0, 0.0, 100.0));
    CHECK(updateUntil(scene, [&] { return scene.loadedChunks().size() == 25; }));
    CHECK(applied.size() == 24 && scene.isChunkLoaded({1, 0, 0}));
    CHECK(std::find(applied.begin(), applied.end(), ChunkCoord{1, 0, 0}) == applied.end());
}

void preparedInline() {
    // No loader threads: prepare runs on the update thread, nearest first, 2 a frame, like load.
    Scene scene("inline");
    const std::thread::id main = std::this_thread::get_id();
    std::vector<ChunkCoord> applied;
    bool onMain = true;
    scene.setChunkSource(ChunkSource::async<std::thread::id>(
        [](const ChunkCoord&) { return std::this_thread::get_id(); },
        [&](Scene&, const ChunkCoord& c, std::thread::id& id) {
            onMain &= id == main;
            applied.push_back(c);
        }));
    ChunkSettings settings = streaming();
    settings.loaderThreads = 0;
    scene.setChunkStreaming(settings);
    scene.setPhysicsFocus(GlobalPosition(100.0, 0.0, 100.0));
    scene.update(Duration::perSecond(60));
    CHECK(applied.size() == 2 && applied[0] == (ChunkCoord{0, 0, 0}) && scene.loadingChunkCount() == 0);
    runUntilLoaded(scene);
    CHECK(applied.size() == 25 && onMain);

    // The same order as a synchronous source, on every run.
    Scene sync("sync");
    SourceLog log;
    sync.setChunkSource(log.source());
    sync.setChunkStreaming(streaming());
    sync.setPhysicsFocus(GlobalPosition(100.0, 0.0, 100.0));
    runUntilLoaded(sync);
    CHECK(log.loads == applied);
}

void destroyedWhileLoading() {
    // A scene destroyed (or given a new source) with chunks queued waits only for what is running.
    std::atomic<int> applied{0};
    {
        Scene scene("destroyed");
        scene.setChunkSource(ChunkSource::async<int>(
            [](const ChunkCoord&) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                return 0;
            },
            [&](Scene&, const ChunkCoord&, int&) { ++applied; }));
        scene.setChunkStreaming(streaming());
        scene.update(Duration::perSecond(60));
        CHECK(scene.loadingChunkCount() == 25);
        scene.setChunkSource({}); // the queued ones are dropped
        CHECK(scene.loadingChunkCount() == 0);
        scene.setChunkSource(ChunkSource::async<int>(
            [](const ChunkCoord&) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                return 0;
            },
            [&](Scene&, const ChunkCoord&, int&) { ++applied; }));
        scene.update(Duration::perSecond(60));
    }
    CHECK(applied.load() == 0); // nothing applied after the scene is gone
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    nova::Log::init();
    nova::Log::core().set_level(spdlog::level::off);
    const std::vector<std::pair<const char*, std::function<void()>>> tests = {
        {"grid: chunk of a position, the axes chosen", grid},
        {"loading: the 5x5 nearest first, a budget per frame, any axes", loading},
        {"the seam: rings go around the circular world", seam},
        {"hysteresis: a border walked back and forth changes nothing", hysteresis},
        {"unloading: after a delay out of the kept ring, streamed entities", unloading},
        {"dormancy: out of the physics ring and back as it was", dormancy},
        {"dormancy of characters and joints", dormantCharactersAndJoints},
        {"clear() and a new grid load the chunks again; neighbors at the seam", resetAndRegrid},
        {"async: prepared on loader threads, applied on the update thread", asyncLoading},
        {"async: chunks left behind while being prepared are dropped", asyncDropped},
        {"async: what prepare throws leaves the chunk empty", asyncFailure},
        {"async with no loader threads: inline and in order", preparedInline},
        {"async: a scene destroyed or given a new source while loading", destroyedWhileLoading},
    };
    for (auto& [name, fn] : tests) {
        const int before = g_failures;
        fn();
        std::printf("[%s] %s\n", g_failures == before ? " OK " : "FAIL", name);
    }
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

// Streaming of a large world by chunks (Chunks.h): the focus chunk with hysteresis, the rings of
// loaded and kept chunks with the game's ChunkSource, and the dormancy of what is beyond the
// physics ring. Distances between chunks come from shortest GlobalOffsets, so the seam of the
// circular world needs no special case. Chunks with ChunkSource::prepare are made on the
// ChunkLoader's threads and applied on the update thread.
#include "nova/scene/Scene.h"

#include "nova/core/Log.h"
#include "nova/scene/ChunkLoader.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <vector>

namespace nova {

namespace {
// a / b rounded down (b > 0).
i64 floorDiv(i64 a, i64 b) { return a / b - ((a % b != 0 && a < 0) ? 1 : 0); }
} // namespace

// ------------------------------------------------------------------ loader --
ChunkLoader::ChunkLoader(u32 threads) {
    m_threads.reserve(threads);
    for (u32 i = 0; i < threads; ++i) m_threads.emplace_back([this] { work(); });
}

ChunkLoader::~ChunkLoader() {
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
        m_queue.clear();
    }
    m_wake.notify_all();
    for (std::thread& t : m_threads) t.join();
}

void ChunkLoader::submit(std::shared_ptr<ChunkJob> job) {
    {
        std::lock_guard lock(m_mutex);
        m_queue.push_back(std::move(job));
    }
    m_wake.notify_one();
}

void ChunkLoader::run(ChunkJob& job) {
    try {
        job.data = job.prepare(job.coord);
    } catch (const std::exception& e) {
        job.error = e.what();
        if (job.error.empty()) job.error = "exception";
    } catch (...) {
        job.error = "unknown exception";
    }
    job.done.store(true, std::memory_order_release);
}

void ChunkLoader::work() {
    for (;;) {
        std::shared_ptr<ChunkJob> job;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [&] { return m_stop || !m_queue.empty(); });
            if (m_stop) return;
            job = std::move(m_queue.front());
            m_queue.pop_front();
        }
        if (!job->cancelled.load(std::memory_order_relaxed)) run(*job);
    }
}

// ------------------------------------------------------------------- grid --
i64 Scene::chunkSteps() const { return std::max<i64>(m_chunks.size.raw_value(), 1); } // Length raw = world steps

ChunkCoord Scene::chunkOf(const GlobalPosition& p) const {
    ChunkCoord c;
    for (int i = 0; i < 3; ++i)
        if (m_chunks.axes[i]) c[i] = floorDiv(p.raw(i), chunkSteps());
    return c;
}

GlobalPosition Scene::chunkCorner(const ChunkCoord& c) const {
    const i64 s = chunkSteps();
    return GlobalPosition::fromRaw(m_chunks.axes[0] ? c.x * s : 0, m_chunks.axes[1] ? c.y * s : 0, m_chunks.axes[2] ? c.z * s : 0);
}

// Chunks from the focus chunk to the one `p` is in, per axis (the shortest way around the world).
ChunkCoord Scene::chunkDelta(const GlobalPosition& p) const {
    const GlobalOffset o = p - chunkCorner(m_focusChunk);
    ChunkCoord d;
    for (int i = 0; i < 3; ++i)
        if (m_chunks.axes[i]) d[i] = floorDiv(o[i], chunkSteps());
    return d;
}

// The ring `p` is in: the largest number of chunks between it and the focus chunk on an axis.
i64 Scene::chunkRing(const GlobalPosition& p) const {
    const ChunkCoord d = chunkDelta(p);
    return std::max({std::abs(d.x), std::abs(d.y), std::abs(d.z)});
}

void Scene::updateFocusChunk(const GlobalPosition& focus) {
    if (!m_hasFocusChunk) {
        m_focusChunk = chunkOf(focus);
        m_hasFocusChunk = true;
        return;
    }
    // Hysteresis: the focus chunk changes only when the focus is 1/8 of a chunk past its border.
    const i64 s = chunkSteps(), margin = s / 8;
    const GlobalOffset o = focus - chunkCorner(m_focusChunk);
    for (int i = 0; i < 3; ++i)
        if (m_chunks.axes[i] && (o[i] < -margin || o[i] >= s + margin)) {
            m_focusChunk = chunkOf(focus);
            return;
        }
}

// --------------------------------------------------------------------- API --
void Scene::setChunkStreaming(const ChunkSettings& settings) {
    const bool loaderChanged = settings.loaderThreads != m_chunks.loaderThreads;
    // A new grid: what was loaded is unloaded with the old one (its coordinates mean other places
    // now), and the new grid loads again around the focus.
    if (settings.size.raw_value() != m_chunks.size.raw_value() || settings.axes != m_chunks.axes) {
        cancelChunkLoads();
        while (!m_loadedChunks.empty()) unloadChunk(m_loadedChunks.begin()->first);
    }
    m_chunks = settings;
    if (!m_chunks.enabled) cancelChunkLoads();
    if (loaderChanged && m_chunkLoader) {
        cancelChunkLoads(); // their jobs were queued on the old threads
        m_chunkLoader.reset();
    }
    m_chunks.physicsRadius = std::max(m_chunks.physicsRadius, 0);
    m_chunks.loadRadius = std::max(m_chunks.loadRadius, 0);
    m_chunks.unloadRadius = std::max(m_chunks.unloadRadius, m_chunks.loadRadius);
    m_hasFocusChunk = false; // taken again from the focus
    for (int i = 0; i < 3; ++i)
        if (m_chunks.enabled && m_chunks.axes[i] && m_worldSize.steps[i] % chunkSteps() != 0)
            NOVA_CORE_WARN("Scene: chunks of {} m do not divide axis {} of the world ({} m): the chunk at its seam is smaller",
                           toDouble(m_chunks.size), i, m_worldSize.size(i));
}

void Scene::setChunkSource(ChunkSource source) {
    cancelChunkLoads(); // prepared with the previous source
    m_chunkSource = std::move(source);
}

void Scene::resetChunks() {
    cancelChunkLoads();
    m_loadedChunks.clear();
    m_hasFocusChunk = false;
}

ChunkCoord Scene::neighborChunk(const ChunkCoord& c, i64 dx, i64 dy, i64 dz) const {
    const i64 s = chunkSteps();
    return chunkOf(chunkCorner(c) + GlobalOffset(dx * s, dy * s, dz * s)); // around the world
}

void Scene::cancelChunkLoads() {
    for (auto& [c, job] : m_pendingChunks) job->cancelled.store(true, std::memory_order_relaxed);
    m_pendingChunks.clear();
}

bool Scene::isChunkLoaded(const ChunkCoord& c) const { return m_loadedChunks.contains(c); }

std::vector<ChunkCoord> Scene::loadedChunks() const {
    std::vector<ChunkCoord> out;
    out.reserve(m_loadedChunks.size());
    for (const auto& [c, state] : m_loadedChunks) out.push_back(c);
    return out;
}

ChunkCoord Scene::focusChunk() const { return m_focusChunk; }

bool Scene::isDormant(Entity e) const {
    return e.valid() && (m_dormantBodies.contains(e.handle()) || m_dormantCharacters.contains(e.handle()));
}

// ------------------------------------------------------------------ update --
void Scene::updateChunks(Duration frame) {
    if (!m_chunks.enabled) return;
    updateFocusChunk(currentFocus());
    loadChunks();

    // Chunks still being prepared that left the kept ring: dropped (what they make is not applied).
    for (auto it = m_pendingChunks.begin(); it != m_pendingChunks.end();) {
        if (chunkRing(chunkCorner(it->first)) > m_chunks.unloadRadius) {
            it->second->cancelled.store(true, std::memory_order_relaxed);
            it = m_pendingChunks.erase(it);
        } else {
            ++it;
        }
    }

    // Loaded chunks out of the kept ring: unloaded after unloadDelay out of it.
    std::vector<ChunkCoord> leaving;
    for (auto& [c, state] : m_loadedChunks) {
        if (chunkRing(chunkCorner(c)) <= m_chunks.unloadRadius) {
            state.outFor = Duration();
            continue;
        }
        state.outFor += frame;
        if (state.outFor >= m_chunks.unloadDelay) leaving.push_back(c);
    }
    for (const ChunkCoord& c : leaving) unloadChunk(c);

    // Streamed entities that wandered beyond the kept ring into a chunk that is not loaded.
    std::vector<entt::entity> strays;
    for (auto [e, streamed, t] : m_registry.view<StreamedComponent, TransformComponent>().each())
        if (streamed.unload && chunkRing(t.position) > m_chunks.unloadRadius && !m_loadedChunks.contains(chunkOf(t.position))) strays.push_back(e);
    for (entt::entity e : strays) destroyEntity(Entity{e, this});
}

// The game saves what changed, then the streamed entities in the chunk go.
void Scene::unloadChunk(const ChunkCoord& c) {
    if (m_chunkSource.unload) m_chunkSource.unload(*this, c);
    std::vector<entt::entity> gone;
    for (auto [e, streamed, t] : m_registry.view<StreamedComponent, TransformComponent>().each())
        if (streamed.unload && chunkOf(t.position) == c) gone.push_back(e);
    for (entt::entity e : gone) destroyEntity(Entity{e, this});
    m_loadedChunks.erase(c);
}

// The chunks of the loaded ring that are not loaded: loaded (ChunkSource::load) or prepared on the
// loader threads (ChunkSource::prepare) nearest first; those prepared are applied nearest first as
// they get ready. At most loadsPerFrame loaded or applied in one update.
void Scene::loadChunks() {
    // Every chunk of the loaded ring (once, even when the ring is wider than a small world).
    const i32 r = m_chunks.loadRadius;
    const i32 rx = m_chunks.axes[0] ? r : 0, ry = m_chunks.axes[1] ? r : 0, rz = m_chunks.axes[2] ? r : 0;
    std::vector<std::pair<i64, ChunkCoord>> wanted; // (squared distance in chunks, chunk)
    for (i32 dx = -rx; dx <= rx; ++dx)
        for (i32 dy = -ry; dy <= ry; ++dy)
            for (i32 dz = -rz; dz <= rz; ++dz) {
                const ChunkCoord c = neighborChunk(m_focusChunk, dx, dy, dz);
                if (m_loadedChunks.contains(c) || m_pendingChunks.contains(c)) continue;
                const i64 d2 = i64(dx) * dx + i64(dy) * dy + i64(dz) * dz;
                if (std::none_of(wanted.begin(), wanted.end(), [&](const auto& w) { return w.second == c; }))
                    wanted.emplace_back(d2, c);
            }
    // Nearest first (ties in a fixed order: the same on every run).
    std::sort(wanted.begin(), wanted.end());
    size_t budget = m_chunks.loadsPerFrame == 0 ? SIZE_MAX : m_chunks.loadsPerFrame;

    const bool threaded = m_chunkSource.prepare && m_chunks.loaderThreads > 0;
    if (!threaded) { // everything on this thread, deterministic
        for (size_t i = 0; i < wanted.size() && budget > 0; ++i, --budget) {
            const ChunkCoord c = wanted[i].second;
            if (m_chunkSource.prepare) {
                ChunkJob job;
                job.coord = c;
                job.prepare = m_chunkSource.prepare;
                ChunkLoader::run(job);
                finishChunk(c, job);
            } else {
                m_loadedChunks[c] = {};
                if (m_chunkSource.load) m_chunkSource.load(*this, c);
            }
        }
        return;
    }

    // Queue what is wanted, nearest first; the threads take it in that order.
    if (!m_chunkLoader) m_chunkLoader = std::make_unique<ChunkLoader>(m_chunks.loaderThreads);
    for (const auto& [d2, c] : wanted) {
        auto job = std::make_shared<ChunkJob>();
        job->coord = c;
        job->prepare = m_chunkSource.prepare;
        m_pendingChunks[c] = job;
        m_chunkLoader->submit(std::move(job));
    }

    // Apply what is ready, nearest first (ties in a fixed order).
    std::vector<std::pair<i64, ChunkCoord>> ready;
    for (const auto& [c, job] : m_pendingChunks)
        if (job->done.load(std::memory_order_acquire)) {
            const ChunkCoord d = chunkDelta(chunkCorner(c));
            ready.emplace_back(d.x * d.x + d.y * d.y + d.z * d.z, c);
        }
    std::sort(ready.begin(), ready.end());
    for (size_t i = 0; i < ready.size() && budget > 0; ++i, --budget) {
        const ChunkCoord c = ready[i].second;
        const auto it = m_pendingChunks.find(c);
        if (it == m_pendingChunks.end()) continue; // dropped by an apply (a new source)
        const std::shared_ptr<ChunkJob> job = std::move(it->second);
        m_pendingChunks.erase(it);
        finishChunk(c, *job);
    }
}

// A prepared chunk becomes loaded: its data applied, or nothing if prepare threw.
void Scene::finishChunk(const ChunkCoord& c, ChunkJob& job) {
    m_loadedChunks[c] = {};
    if (!job.error.empty()) {
        NOVA_CORE_ERROR("Scene: preparing chunk {}, {}, {} failed: {} (it stays empty)", c.x, c.y, c.z, job.error);
        return;
    }
    if (m_chunkSource.apply) m_chunkSource.apply(*this, c, std::move(job.data));
}

// Bodies and characters beyond the physics ring leave the physics engine (their velocities kept)
// and come back as they were when the focus comes near. Joints to them wait (syncJoints).
void Scene::updateDormancy() {
    const bool streaming = m_chunks.enabled;
    if (streaming) updateFocusChunk(currentFocus());
    auto inPhysics = [&](const GlobalPosition& p) { return !streaming || chunkRing(p) <= m_chunks.physicsRadius; };

    for (auto [e, rb, t] : m_registry.view<RigidBodyComponent, TransformComponent>().each()) {
        const bool near = inPhysics(t.position);
        if (!near && rb.body) {
            Dormant d;
            if (rb.type == physics::BodyType::Dynamic) {
                d.velocity = SpeedVec(m_physics->linearVelocity(rb.body));
                d.spin = AngleSpeedVec(m_physics->angularVelocity(rb.body));
            }
            for (auto [je, jc] : m_registry.view<JointComponent>().each())
                if (jc.joint && (je == e || jc.connectedBody == rb.body)) destroyJoint(jc);
            m_physics->destroyBody(rb.body);
            rb.body = {};
            m_dormantBodies[e] = d;
        } else if (near) {
            if (auto it = m_dormantBodies.find(e); it != m_dormantBodies.end()) {
                const Dormant d = it->second;
                m_dormantBodies.erase(it);
                createBody(e);
                if (rb.body && rb.type == physics::BodyType::Dynamic) {
                    m_physics->setLinearVelocity(rb.body, d.velocity.toGlm());
                    m_physics->setAngularVelocity(rb.body, d.spin.toGlm());
                }
            }
        }
    }
    for (auto [e, cc, t] : m_registry.view<CharacterControllerComponent, TransformComponent>().each()) {
        const bool near = inPhysics(t.position);
        if (!near && cc.character) {
            m_physics->destroyCharacter(cc.character); // its velocity stays in the component
            cc.character = {};
            m_dormantCharacters.insert(e);
        } else if (near) {
            m_dormantCharacters.erase(e); // syncCharacters makes it again
        }
    }
}

} // namespace nova

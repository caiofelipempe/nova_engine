#pragma once

/// @file
/// @brief Streaming of a large world by chunks: the grid, its settings and what the game plugs in.
///
/// The world is cut into chunks (256 m by default) along the axes you choose (ChunkSettings::axes:
/// X only, X and Z, all three...). Around the focus (the player, the camera: Scene::setPhysicsFocus)
/// the scene keeps three rings, in chunks on every subdivided axis:
/// - **physics** (`physicsRadius`, 1 = 3×3): bodies, characters and joints simulate. Farther ones
///   are **dormant**: out of the physics engine, their pose kept in their transform and their
///   velocities saved, and back as they were when the focus comes near;
/// - **loaded** (`loadRadius`, 2 = 5×5): every chunk in it is loaded (ChunkSource::load), nearest
///   first, at most `loadsPerFrame` a frame;
/// - **kept** (`unloadRadius`, 3 = 7×7): a loaded chunk is unloaded (ChunkSource::unload) only
///   after staying out of it for `unloadDelay`.
/// The focus chunk itself changes only when the focus is 1/8 of a chunk past its border, so walking
/// back and forth on a border loads, unloads and wakes nothing.
///
/// The engine owns the mechanism; the **content** is the game's: ChunkSource::load creates the
/// chunk's entities (procedurally, from prefabs or files) and marks them with StreamedComponent.
/// When the chunk unloads, the streamed entities that are in it then (where they are, not where
/// they were made) are destroyed, after ChunkSource::unload (to save what changed). Entities
/// without StreamedComponent (the player) are never unloaded.
///
/// Heavy chunks (files, terrain, models) load off the update thread: split the source in
/// ChunkSource::prepare, which runs on a loader thread with no access to the scene and returns the
/// chunk's data, and ChunkSource::apply, which makes the entities from it on the update thread
/// (ChunkSource::async gives it typed data). Chunks are prepared nearest first and applied nearest
/// first as they get ready, at most `loadsPerFrame` a frame; one that leaves the kept ring before
/// it is applied is dropped. Which frame a chunk appears in then depends on the threads: for
/// lockstep or replays, set `loaderThreads` to 0 (prepare runs on the update thread) or use `load`.

#include "nova/core/Base.h"
#include "nova/math/Scalar.h"
#include "nova/math/Time.h"

#include <array>
#include <functional>
#include <memory>
#include <utility>

namespace nova {

class Scene;

/// @brief A chunk of the grid: its index on each axis (0 on the axes that are not subdivided).
struct ChunkCoord {
    i64 x = 0, y = 0, z = 0;

    i64& operator[](int i) { return i == 0 ? x : i == 1 ? y : z; }
    i64 operator[](int i) const { return i == 0 ? x : i == 1 ? y : z; }
    friend bool operator==(const ChunkCoord&, const ChunkCoord&) = default;
    friend auto operator<=>(const ChunkCoord&, const ChunkCoord&) = default;
};

/// @brief How the world is streamed (Scene::setChunkStreaming).
struct ChunkSettings {
    bool enabled = false;                        ///< Off: everything is loaded and simulated.
    Length size = Length(256.0);                 ///< Edge of a chunk (m). Should divide the world's axes.
    std::array<bool, 3> axes{true, false, true}; ///< The axes cut into chunks (default X and Z).
    i32 physicsRadius = 1;                       ///< Chunks around the focus that simulate (1 = 3×3).
    i32 loadRadius = 2;                          ///< Chunks around the focus that are loaded (2 = 5×5).
    i32 unloadRadius = 3;                        ///< Loaded chunks are kept up to here (3 = 7×7)...
    Duration unloadDelay = Duration::seconds(2); ///< ...and unloaded after being out this long.
    u32 loadsPerFrame = 2;                       ///< Most chunks loaded or applied in one update (0: no limit).
    u32 loaderThreads = 1;                       ///< Threads running ChunkSource::prepare (0: the update thread).
};

/// @brief A chunk's data, made by ChunkSource::prepare for ChunkSource::apply (any type).
using ChunkData = std::shared_ptr<void>;

/// @brief What the game plugs in to fill and empty chunks (Scene::setChunkSource).
///
/// Either `load` (everything on the update thread) or `prepare` and `apply` (the work that needs no
/// scene on a loader thread); when `prepare` is set, `load` is not used.
struct ChunkSource {
    /// @brief Creates the chunk's content (mark its entities with StreamedComponent).
    std::function<void(Scene&, const ChunkCoord&)> load;
    /// @brief Called before the chunk's streamed entities are destroyed (to save what changed).
    std::function<void(Scene&, const ChunkCoord&)> unload;
    /// @brief Builds the chunk's data on a loader thread: must not touch the scene, and must be
    ///        safe to run for several chunks at once. What it throws is logged and the chunk stays
    ///        empty (loaded, apply not called).
    std::function<ChunkData(const ChunkCoord&)> prepare;
    /// @brief Creates the chunk's content from what prepare made, on the update thread.
    std::function<void(Scene&, const ChunkCoord&, ChunkData)> apply;

    /// @brief A source that prepares a `T` on a loader thread and applies it on the update thread.
    template <class T, class Prepare, class Apply>
    static ChunkSource async(Prepare prepare, Apply apply, std::function<void(Scene&, const ChunkCoord&)> unload = {}) {
        ChunkSource s;
        s.prepare = [prepare = std::move(prepare)](const ChunkCoord& c) -> ChunkData {
            return std::make_shared<T>(prepare(c));
        };
        s.apply = [apply = std::move(apply)](Scene& scene, const ChunkCoord& c, ChunkData data) {
            apply(scene, c, *static_cast<T*>(data.get()));
        };
        s.unload = std::move(unload);
        return s;
    }
};

/// @brief Marks an entity as part of the streamed world: destroyed when the chunk it is in unloads
///        (or when it goes beyond the kept ring). Entities without it are never unloaded.
struct StreamedComponent {
    bool unload = true; ///< False: kept loaded for now (carried by the player...); true again to stream it.
};

} // namespace nova

#pragma once

/// @file
/// @brief Internal: the threads that run ChunkSource::prepare for the scene's streaming.

#include "nova/scene/Chunks.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nova {

/// @brief One chunk being prepared. Its fields after `done` are written by the worker before
///        `done` is set (release) and read by the update thread after it reads `done` (acquire).
struct ChunkJob {
    ChunkCoord coord;
    std::function<ChunkData(const ChunkCoord&)> prepare; // a copy: the source may change meanwhile
    std::atomic<bool> cancelled{false};                  // skipped if not started yet
    std::atomic<bool> done{false};
    ChunkData data;
    std::string error; // what prepare threw (empty: it did not)
};

/// @brief A small pool of threads taking ChunkJobs in the order they were queued.
class ChunkLoader : NonCopyable {
public:
    explicit ChunkLoader(u32 threads);
    /// @brief Cancels what has not started and waits for what is running.
    ~ChunkLoader();

    void submit(std::shared_ptr<ChunkJob> job);
    u32 threads() const { return static_cast<u32>(m_threads.size()); }

    /// @brief Runs a job on the calling thread (the loader with no threads).
    static void run(ChunkJob& job);

private:
    void work();

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::shared_ptr<ChunkJob>> m_queue;
    bool m_stop = false;
    std::vector<std::thread> m_threads;
};

} // namespace nova

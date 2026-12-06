// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pool behind parallel.h: one process-wide set of worker threads, made on first use, that take
// the pieces of one call at a time by an atomic counter shared with the caller.

#include "common/parallel.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "common/joining_thread.h"

namespace openrac::parallel {

namespace {

// One call's work. A thread that finishes its last piece after the call returned still holds it,
// so a later call never hands it this call's body.
struct Job {
    // The caller's body; it lives until run() returns, which waits for every piece first.
    const std::function<void(std::size_t)>* body = nullptr;
    // The number of pieces.
    std::size_t count = 0;
    // The next piece to hand out. Atomic; every thread draining the job takes from it.
    std::atomic<std::size_t> next{0};
    // The pieces that have returned. Atomic; the thread that takes it to `count` notifies.
    std::atomic<std::size_t> done{0};
    // Guards `error`.
    std::mutex error_mutex;
    // The first exception a piece threw, or none. Guarded by `error_mutex`.
    std::exception_ptr error;
};

// The worker threads and the one job they share at a time.
//
// Not copyable; one lives for the whole process (pool()). Any thread may call run(). Calls take
// `m_call` to have the workers; a call that cannot runs its pieces on its caller alone. The
// workers wait on `m_wake` for a new job and the caller on `m_finished` for its last piece.
class Pool {
public:
    // Starts the workers: two fewer than the machine's hardware threads, at most 3, none on two
    // threads or fewer (see workers() in parallel.h).
    Pool() {
        // Two hardware threads are left to the game's and the render thread; up to 3 of the rest
        // become workers.
        const unsigned threads = std::thread::hardware_concurrency();
        const std::size_t count = threads > 2 ? std::min<std::size_t>(threads - 2, 3) : 0;

        // Each worker runs work() on its own thread until the pool goes.
        for (std::size_t i = 0; i < count; ++i) {
            m_threads.emplace_back([this] { work(); });
        }
    }

    // Tells the workers to stop, then joins them.
    ~Pool() {
        // The flag is set under the lock the workers wait with, so none misses the wake below.
        {
            const std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_wake.notify_all();
        // Joins the workers, which see `m_stopping` and return.
        m_threads.clear();
    }

    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    // Returns the number of worker threads.
    [[nodiscard]] std::size_t size() const { return m_threads.size(); }

    // Runs body(i) for each i in [0, count), as parallel::for_each says, and returns when all have.
    void run(std::size_t count, const std::function<void(std::size_t)>& body) {
        auto job = std::make_shared<Job>();

        job->body = &body;
        job->count = count;
        // Another thread's call (the render thread's beside the game's) or one from inside a body
        // has the threads: this one runs on its caller alone.
        const std::unique_lock call(m_call, std::try_to_lock);
        const bool share = call.owns_lock() && !m_threads.empty() && count > 1;

        // The workers are given the job and woken; the generation tells them it is a new one.
        if (share) {
            {
                const std::lock_guard lock(m_mutex);
                m_job = job;
                ++m_generation;
            }
            m_wake.notify_all();
        }

        // The caller takes pieces too, until none is left to start.
        drain(*job);

        // Pieces a worker started may still run: wait for the last, then take the job back.
        if (share) {
            std::unique_lock lock(m_mutex);

            // The predicate runs on this thread under `m_mutex`, each time the wait wakes.
            m_finished.wait(lock, [&] { return job->done.load() == count; });
            m_job.reset();
        }

        // The first exception a piece threw goes to the caller, now that every piece is done.
        if (job->error) {
            std::rethrow_exception(job->error);
        }
    }

private:
    // Runs `job`'s pieces one after another, each taken from its counter, until none is left.
    // Called by run() on its caller and by work() on each worker; several threads drain one job at
    // once. Catches what a piece throws and keeps the first.
    void drain(Job& job) {
        // Ends when the counter has passed the last piece.
        for (;;) {
            const std::size_t i = job.next.fetch_add(1);

            // Every piece is taken; the ones still running finish on their own threads.
            if (i >= job.count) {
                return;
            }

            // One piece's exception does not stop the others; it is kept for the caller.
            try {
                (*job.body)(i);
            } catch (...) {
                const std::lock_guard lock(job.error_mutex);

                // Only the first exception is kept.
                if (!job.error) {
                    job.error = std::current_exception();
                }
            }

            // The thread that finishes the last piece wakes the caller waiting in run(). The lock
            // keeps the notify from falling between the caller's check and its wait.
            if (job.done.fetch_add(1) + 1 == job.count) {
                const std::lock_guard lock(m_mutex);

                m_finished.notify_all();
            }
        }
    }

    // The loop each worker thread runs: waits for a new job or the end, and drains each job it
    // gets. Returns once the pool is stopping.
    void work() {
        // The last generation this worker took, so it takes each job once.
        std::uint64_t seen = 0;

        // Ends by the return below when the pool is stopping.
        for (;;) {
            std::shared_ptr<Job> job;

            // The job is read under the lock run() sets it with.
            {
                std::unique_lock lock(m_mutex);
                // The predicate runs on this worker under `m_mutex`, each time the wait wakes.
                m_wake.wait(lock, [&] { return m_stopping || m_generation != seen; });

                // The pool is going; the worker ends.
                if (m_stopping) {
                    return;
                }

                seen = m_generation;
                job = m_job;
            }

            // A job already finished and taken back by run() leaves nothing to drain.
            if (job) {
                drain(*job);
            }
        }
    }

    // Held by the call that has the workers.
    std::mutex m_call;
    // Guards `m_job`, `m_generation` and `m_stopping`.
    std::mutex m_mutex;
    // Wakes the workers for a new job or for the end.
    std::condition_variable m_wake;
    // Wakes run()'s caller when its job's last piece is done.
    std::condition_variable m_finished;
    // The job the workers are to drain, or none. Guarded by `m_mutex`.
    std::shared_ptr<Job> m_job;
    // Counts the jobs handed out, so a worker tells a new job from one it has drained. Guarded by
    // `m_mutex`.
    std::uint64_t m_generation = 0;
    // True once the destructor has begun. Guarded by `m_mutex`.
    bool m_stopping = false;
    // The workers. Declared last, so they are joined first when the pool goes, while the rest still
    // exists.
    std::vector<JoiningThread> m_threads;
};

// Returns the process's one pool, made on the first call from any thread.
Pool& pool() {
    static Pool instance;

    return instance;
}

}  // namespace

void for_each(std::size_t count, const std::function<void(std::size_t)>& body) {
    pool().run(count, body);
}

std::size_t workers() {
    return pool().size();
}

}  // namespace openrac::parallel

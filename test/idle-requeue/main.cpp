/// @file
/// A job that answers `resume` with nothing done is requeued by the worker that ran it, and that
/// worker goes straight back to dequeue(): the job stays on one thread, and no sleeping worker is
/// woken for it. A job enqueued from outside still wakes a sleeper and runs at once.
///
/// Probabilistic on the red side only: before the change a notify_one() per requeue wakes some
/// other worker, which then competes for the job; with 4 workers and 25 ms of polling the job
/// visits more than one thread every time in practice. Green is deterministic: nobody is woken.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory_resource>
#include <thread>

#include <actor-zeta.hpp>

using namespace actor_zeta;

namespace {

    constexpr size_t kThreads = 4;
    constexpr int kWaitMs = 50;

    // Never settles: every resume() is an empty poll. Only the turn holder touches `seen`.
    struct idle_poller {
        std::thread::id seen[kThreads + 1];
        size_t nseen = 0;                  // the turn holder's count
        std::atomic<size_t> published{0};  // the same, for the main thread to read
        std::atomic<bool> stop{false};
        std::atomic<bool> finished{false};

        scheduler::resume_info resume(size_t) {
            if (stop.load(std::memory_order_acquire)) {
                finished.store(true, std::memory_order_release);
                return {scheduler::resume_result::awaiting, 1};
            }
            const auto id = std::this_thread::get_id();
            bool known = false;
            for (size_t i = 0; i < nseen; ++i) {
                known = known || seen[i] == id;
            }
            if (!known && nseen < kThreads + 1) {
                seen[nseen++] = id;
                published.store(nseen, std::memory_order_release);
            }
            return {scheduler::resume_result::resume, 0};
        }
    };

    struct fresh_job {
        std::atomic<bool> ran{false};
        scheduler::resume_info resume(size_t) {
            ran.store(true, std::memory_order_release);
            return {scheduler::resume_result::awaiting, 1};
        }
    };

} // namespace

int main() {
    scheduler::sharing_scheduler sched(std::pmr::get_default_resource(), kThreads, 100);
    sched.start();

    idle_poller poller;
    fresh_job fresh;
    sched.enqueue(&poller);
    std::this_thread::sleep_for(std::chrono::milliseconds(kWaitMs / 2));

    // Counted before the outside enqueue: that one may legitimately wake a worker that takes the poller.
    const size_t visited = poller.published.load(std::memory_order_acquire);

    // An outside enqueue wakes a sleeper even while one worker spins on the poller.
    sched.enqueue(&fresh);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kWaitMs);
    while (!fresh.ran.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    const bool fresh_ran = fresh.ran.load(std::memory_order_acquire);

    poller.stop.store(true, std::memory_order_release);
    while (!poller.finished.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    sched.stop();

    int rc = 0;
    if (visited != 1) {
        std::printf("an idle job visited %zu threads in %d ms (want 1): a requeue woke another worker\n",
                    visited, kWaitMs / 2);
        rc = 1;
    }
    if (!fresh_ran) {
        std::printf("a job enqueued from outside did not run while another job polled\n");
        rc = 1;
    }
    if (rc == 0) {
        std::printf("the idle job stayed on one thread; the outside enqueue still ran at once\n");
    }
    return rc;
}

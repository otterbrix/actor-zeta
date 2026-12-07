/// @file
/// A job that answers `resume` with nothing done is requeued by the worker that ran it, and that
/// worker goes straight back to dequeue(): the job stays on its thread, and no sleeping worker is
/// woken for it. A job enqueued from outside still wakes a sleeper and runs at once.
///
/// A worker that is still awake -- not yet in dequeue() at start-up, slow under a sanitizer -- may
/// legitimately take the job from the queue while it is there. The worker it was taken from then
/// finds the queue empty and sleeps, and with no wakeup for a requeue nothing wakes it again. So the
/// job changes threads at most once per worker but one, however long it polls. With a notify_one()
/// per requeue a sleeper is woken every time and the job changes threads thousands of times.
///
/// The outside job has no deadline: if no worker wakes for it, the test hangs and ctest's TIMEOUT fails it.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory_resource>
#include <thread>

#include <actor-zeta.hpp>

using namespace actor_zeta;

namespace {

    constexpr size_t kThreads = 4;
    constexpr int kPollMs = 25;  // how long the idle job polls before the check; not a threshold

    // Never settles: every resume() is an empty poll. Only the turn holder touches `last` and `moves`.
    struct idle_poller {
        std::thread::id last;              // the thread of the previous resume
        size_t moves = 0;                  // the turn holder's count of changes of thread
        std::atomic<size_t> published{0};  // the same, for the main thread to read
        std::atomic<bool> stop{false};
        std::atomic<bool> finished{false};

        scheduler::resume_info resume(size_t) {
            if (stop.load(std::memory_order_acquire)) {
                finished.store(true, std::memory_order_release);
                return {scheduler::resume_result::awaiting, 1};
            }
            const auto id = std::this_thread::get_id();
            if (last != std::thread::id{} && last != id) {
                published.store(++moves, std::memory_order_release);
            }
            last = id;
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
    std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));

    // Counted before the outside enqueue: that one may legitimately wake a worker that takes the poller.
    const size_t moves = poller.published.load(std::memory_order_acquire);

    // An outside enqueue wakes a sleeper even while one worker spins on the poller.
    sched.enqueue(&fresh);
    while (!fresh.ran.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    poller.stop.store(true, std::memory_order_release);
    while (!poller.finished.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    sched.stop();

    int rc = 0;
    if (moves >= kThreads) {
        std::printf("an idle job changed threads %zu times in %d ms (at most %zu): a requeue woke another worker\n",
                    moves, kPollMs, kThreads - 1);
        rc = 1;
    }
    if (rc == 0) {
        std::printf("the idle job changed threads at most once per sleeping worker; the outside enqueue still ran\n");
    }
    return rc;
}

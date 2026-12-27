/// @file
/// Relacy model of work_sharing's run queue: one FIFO under a mutex and a condition variable,
/// N workers, an outside enqueue() that notifies, and resume_job_later() that does not -- the
/// worker that requeues goes straight back to dequeue(). The claim to check: no state with a job
/// in the queue and every worker asleep. Relacy reports such a state as a deadlock (the outside
/// thread is gone, so nobody is left to wake the workers). Also checked: every job finishes.
/// The pool below is a copy of work_sharing's hot enqueue / resume_job_later / dequeue path and
/// of the worker's loop -- keep them in step. work_sharing also keeps a separate cold `waiting`
/// ring for handled == 0 idle polls, promoted back into the hot queue on a bounded 1 ms deadline
/// (including while the hot queue stays busy). Linux only, see CMakeLists.txt.
///
///   queue_model            every scenario passes
///   queue_model <mutant>   the scenario the mutant targets fails, with the expected result

#include <relacy/relacy.hpp>

#include <cstdio>
#include <cstring>

namespace {

    enum class mutant {
        none,
        worker_sleeps_after_requeue, // requeues without notify, then waits for a notify instead of dequeue()
        outside_enqueue_no_notify,   // the outside enqueue pushes and does not wake anybody
        drop_handoff_notify,         // leaves waiting non-empty with no timer sleeper without notifying
        drop_promote_notify          // promotes multiple waiting jobs without waking a sleeping sibling
    };

    mutant g_mutant = mutant::none;

    constexpr int kCapacity = 4;

    // Jobs are ids: 0 is the idle poller (answers `resume` with nothing done `polls` times, then
    // finishes), 1 is a plain job (finishes at once).
    struct pool {
        rl::mutex lock;
        rl::condition_variable cv;
        rl::var<int> ring[kCapacity];
        rl::var<int> head;
        rl::var<int> size;
        rl::var<int> remaining; // jobs not finished
        rl::var<int> polls_left;

        void reset(int jobs, int polls) {
            head($) = 0;
            size($) = 0;
            remaining($) = jobs;
            polls_left($) = polls;
        }

        // under `lock`
        void push_back(int job) {
            RL_ASSERT(size($) < kCapacity);
            ring[(head($) + size($)) % kCapacity]($) = job;
            size($) += 1;
        }

        int pop_front() {
            const int job = ring[head($)]($);
            head($) = (head($) + 1) % kCapacity;
            size($) -= 1;
            return job;
        }

        // enqueue(): from outside the workers
        void enqueue(int job) {
            lock.lock($);
            push_back(job);
            lock.unlock($);
            if (g_mutant != mutant::outside_enqueue_no_notify) {
                cv.notify_one($);
            }
        }

        // resume_job_later(): from a worker; it dequeues next, so nobody is woken
        void resume_job_later(int job) {
            lock.lock($);
            push_back(job);
            lock.unlock($);
        }

        // dequeue(); false: everything is finished, the worker leaves
        bool dequeue(int& job) {
            lock.lock($);
            while (size($) == 0 && remaining($) != 0) {
                cv.wait(lock, $);
            }
            if (size($) == 0) {
                lock.unlock($);
                return false;
            }
            job = pop_front();
            lock.unlock($);
            return true;
        }

        void finished() {
            lock.lock($);
            remaining($) -= 1;
            const bool last = remaining($) == 0;
            lock.unlock($);
            if (last) {
                cv.notify_all($); // the workers sleeping on an empty queue leave
            }
        }

        // The worker loop of worker.hpp: dequeue, resume, then requeue on `resume`.
        void worker() {
            int job = 0;
            while (dequeue(job)) {
                bool again = false;
                if (job == 0) { // the poller: a step with nothing handled until its polls run out
                    lock.lock($);
                    if (polls_left($) > 0) {
                        polls_left($) -= 1;
                        again = true;
                    }
                    lock.unlock($);
                }
                if (!again) {
                    finished();
                    continue;
                }
                resume_job_later(job);
                if (g_mutant == mutant::worker_sleeps_after_requeue) {
                    // Sleeps until notified, without looking at the queue: what a requeue that
                    // relied on someone else to wake it would amount to.
                    lock.lock($);
                    if (remaining($) != 0) {
                        cv.wait(lock, $);
                    }
                    lock.unlock($);
                }
            }
        }
    };

    // ---- A: the idle poller is requeued while a second job is enqueued from outside --------------
    struct requeue_vs_outside : rl::test_suite<requeue_vs_outside, 3> {
        pool p;

        void before() { p.reset(2, 2); }

        void thread(unsigned index) {
            if (index == 0) { // the outside thread: both jobs come from it
                p.enqueue(0);
                p.enqueue(1);
                return;
            }
            p.worker(); // two workers
        }

        void after() {
            RL_ASSERT(p.remaining($) == 0);
            RL_ASSERT(p.size($) == 0);
        }
    };

    // ---- B: a lone outside enqueue must wake a sleeping worker -----------------------------------
    struct outside_wakes : rl::test_suite<outside_wakes, 3> {
        pool p;

        void before() { p.reset(1, 0); }

        void thread(unsigned index) {
            if (index == 0) {
                p.enqueue(1);
                return;
            }
            p.worker();
        }

        void after() {
            RL_ASSERT(p.remaining($) == 0);
        }
    };

    // ---- C: waiting_handoff: W1 holds has_wait_sleeper, W2 waits, outside enqueue wakes W1 -----
    struct wait_pool {
        rl::mutex lock;
        rl::condition_variable cv;
        rl::var<int> jobs[kCapacity];
        rl::var<int> jhead;
        rl::var<int> jsize;
        rl::var<int> waiting[kCapacity];
        rl::var<int> whead;
        rl::var<int> wsize;
        rl::var<bool> has_wait_sleeper;
        rl::var<bool> timer_ticked;
        rl::var<int> remaining;
        rl::var<bool> promoted_pair;

        void reset(int rem) {
            jhead($) = 0;
            jsize($) = 0;
            whead($) = 0;
            wsize($) = 0;
            has_wait_sleeper($) = false;
            timer_ticked($) = false;
            remaining($) = rem;
            promoted_pair($) = false;
        }

        void push_job(int j) {
            RL_ASSERT(jsize($) < kCapacity);
            jobs[(jhead($) + jsize($)) % kCapacity]($) = j;
            jsize($) += 1;
        }

        int pop_job() {
            const int j = jobs[jhead($)]($);
            jhead($) = (jhead($) + 1) % kCapacity;
            jsize($) -= 1;
            return j;
        }

        void push_wait(int j) {
            RL_ASSERT(wsize($) < kCapacity);
            waiting[(whead($) + wsize($)) % kCapacity]($) = j;
            wsize($) += 1;
        }

        int pop_wait() {
            const int j = waiting[whead($)]($);
            whead($) = (whead($) + 1) % kCapacity;
            wsize($) -= 1;
            return j;
        }

        void promote_waiting() {
            while (wsize($) != 0) {
                push_job(pop_wait());
            }
            promoted_pair($) = true;
        }

        void finish_one() {
            lock.lock($);
            remaining($) -= 1;
            const bool last = remaining($) == 0;
            lock.unlock($);
            if (last) {
                cv.notify_all($);
            }
        }
    };

    struct waiting_handoff : rl::test_suite<waiting_handoff, 3> {
        wait_pool p;

        void before() {
            p.reset(2);
            p.push_wait(0); // job 0 already in waiting ring
        }

        void thread(unsigned index) {
            if (index == 0) {
                // External enqueue wakes sleeper
                p.lock.lock($);
                p.push_job(1);
                p.lock.unlock($);
                p.cv.notify_one($);
                return;
            }
            // Two workers: modeled 1-shot timer wake when owning has_wait_sleeper
            int job = -1;
            p.lock.lock($);
            for (;;) {
                if (p.remaining($) == 0) {
                    p.lock.unlock($);
                    return;
                }
                if (p.jsize($) != 0) {
                    job = p.pop_job();
                    if (p.wsize($) != 0 && !p.has_wait_sleeper($) &&
                        g_mutant != mutant::drop_handoff_notify) {
                        p.cv.notify_one($);
                    }
                    p.lock.unlock($);
                    break;
                }
                if (p.wsize($) == 0) {
                    p.cv.wait(p.lock, $);
                    continue;
                }
                if (!p.timer_ticked($) && !p.has_wait_sleeper($)) {
                    p.has_wait_sleeper($) = true;
                    // Modeled timer expiration: promote if still empty after yielding
                    p.lock.unlock($);
                    rl::yield(1, $);
                    p.lock.lock($);
                    p.has_wait_sleeper($) = false;
                    if (p.jsize($) == 0 && p.wsize($) != 0) {
                        p.timer_ticked($) = true;
                        p.promote_waiting();
                    }
                    continue;
                }
                p.cv.wait(p.lock, $);
            }
            (void)job;
            p.finish_one();
        }

        void after() {
            RL_ASSERT(p.remaining($) == 0);
        }
    };

    // ---- D: promote_sibling_wake: 2 waiting jobs promoted; job 0 waits for job 1 to start -------
    struct promote_sibling_wake : rl::test_suite<promote_sibling_wake, 2> {
        wait_pool p;
        rl::atomic<bool> started[2];

        void before() {
            p.reset(2);
            p.push_wait(0);
            p.push_wait(1);
            started[0].store(false, rl::memory_order_relaxed);
            started[1].store(false, rl::memory_order_relaxed);
        }

        void thread(unsigned) {
            int job = -1;
            p.lock.lock($);
            for (;;) {
                if (p.remaining($) == 0) {
                    p.lock.unlock($);
                    return;
                }
                if (p.jsize($) != 0) {
                    job = p.pop_job();
                    p.lock.unlock($);
                    break;
                }
                if (p.wsize($) != 0 && !p.promoted_pair($)) {
                    p.promote_waiting();
                    job = p.pop_job();
                    if (g_mutant != mutant::drop_promote_notify) {
                        if (p.jsize($) == 1) {
                            p.cv.notify_one($);
                        } else if (p.jsize($) >= 2) {
                            p.cv.notify_all($);
                        }
                    }
                    p.lock.unlock($);
                    break;
                }
                p.cv.wait(p.lock, $);
            }
            started[job].store(true, rl::memory_order_release);
            // Job 0 requires job 1 to run concurrently on the sibling worker.
            if (job == 0) {
                while (!started[1].load(rl::memory_order_acquire)) {
                    rl::yield(1, $);
                }
            }
            p.finish_one();
        }

        void after() {
            RL_ASSERT(p.remaining($) == 0);
        }
    };

    template<class Scenario>
    rl::test_result_e run() {
        rl::test_params p;
        p.search_type = rl::sched_bound;
        p.context_bound = 4;
        rl::simulate<Scenario>(p);
        if (g_mutant == mutant::none && p.test_result != rl::test_result_success) {
            rl::test_params replay;
            replay.search_type = rl::sched_bound;
            replay.context_bound = 4;
            replay.initial_state = p.final_state;
            replay.iteration_count = 1;
            replay.collect_history = replay.output_history = true;
            rl::simulate<Scenario>(replay);
        }
        return p.test_result;
    }

    rl::test_result_e run_requeue_vs_outside() { return run<requeue_vs_outside>(); }
    rl::test_result_e run_outside_wakes() { return run<outside_wakes>(); }
    rl::test_result_e run_waiting_handoff() { return run<waiting_handoff>(); }
    rl::test_result_e run_promote_sibling_wake() { return run<promote_sibling_wake>(); }

    struct mutant_case {
        const char* name;
        mutant which;
        rl::test_result_e (*scenario)();
        rl::test_result_e expected;
    };

    const mutant_case mutants[] = {
        {"worker_sleeps_after_requeue", mutant::worker_sleeps_after_requeue, run_requeue_vs_outside,
         rl::test_result_deadlock},
        {"outside_enqueue_no_notify", mutant::outside_enqueue_no_notify, run_outside_wakes, rl::test_result_deadlock},
        {"drop_handoff_notify", mutant::drop_handoff_notify, run_waiting_handoff, rl::test_result_deadlock},
        {"drop_promote_notify", mutant::drop_promote_notify, run_promote_sibling_wake, rl::test_result_deadlock},
    };

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        const bool green = run_requeue_vs_outside() == rl::test_result_success &&
                           run_outside_wakes() == rl::test_result_success &&
                           run_waiting_handoff() == rl::test_result_success &&
                           run_promote_sibling_wake() == rl::test_result_success;
        std::printf(green ? "queue model: every scenario passes\n" : "queue model: FAILED\n");
        return green ? 0 : 1;
    }
    for (const auto& c : mutants) {
        if (std::strcmp(argv[1], c.name) != 0) {
            continue;
        }
        g_mutant = c.which;
        const rl::test_result_e got = c.scenario();
        if (got == c.expected) {
            std::printf("mutant %s: caught (%s)\n", c.name, rl::test_result_str(got));
            return 0;
        }
        std::printf("mutant %s: NOT caught as %s, got %s\n", c.name, rl::test_result_str(c.expected),
                    rl::test_result_str(got));
        return 1;
    }
    std::printf("unknown mutant: %s\n", argv[1]);
    return 2;
}

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory_resource>
#include <mutex>
#include <new>

#include <actor-zeta/scheduler/forwards.hpp>
#include <actor-zeta/scheduler/job_ptr.hpp>
#include <actor-zeta/scheduler/policy/unprofiled.hpp>

namespace actor_zeta { namespace scheduler {

    class work_sharing : public unprofiled {
    public:
        ~work_sharing() override;

        // One PMR-backed ring of job_ptr values. Grows by doubling and never shrinks:
        // once warmed up, enqueue/requeue allocates nothing.
        struct job_ring {
            explicit job_ring(std::pmr::memory_resource* res)
                : resource(res) {}

            ~job_ring() {
                if (jobs) {
                    resource->deallocate(jobs, capacity * sizeof(job_ptr), alignof(job_ptr));
                }
            }

            job_ring(const job_ring&) = delete;
            job_ring& operator=(const job_ring&) = delete;

            bool empty() const noexcept { return size == 0; }

            // Under coordinator_data::lock.
            void push_back(job_ptr job) {
                if (size == capacity) {
                    grow();
                }
                new (jobs + (head + size) % capacity) job_ptr(job);
                ++size;
            }

            job_ptr pop_front() noexcept {
                const job_ptr job = jobs[head];
                head = (head + 1) % capacity;
                --size;
                return job;
            }

            std::pmr::memory_resource* resource;
            job_ptr* jobs = nullptr;
            std::size_t capacity = 0;
            std::size_t head = 0;
            std::size_t size = 0;

        private:
            void grow() {
                const std::size_t bigger = capacity == 0 ? 64 : capacity * 2;
                auto* fresh = static_cast<job_ptr*>(resource->allocate(bigger * sizeof(job_ptr), alignof(job_ptr)));
                for (std::size_t i = 0; i < size; ++i) {
                    new (fresh + i) job_ptr(jobs[(head + i) % capacity]);
                }
                if (jobs) {
                    resource->deallocate(jobs, capacity * sizeof(job_ptr), alignof(job_ptr));
                }
                jobs = fresh;
                capacity = bigger;
                head = 0;
            }
        };

        // Two FIFOs under one lock:
        // - jobs: hot runnable queue (outside enqueue() and handled > 0 requeues).
        // - waiting: cold ring for idle polls (handled == 0, e.g. suspended co_await),
        //   promoted back to jobs at most once per kWaitPollInterval so idle waiters
        //   neither burn cores nor starve active jobs.
        struct coordinator_data {
            static constexpr auto kWaitPollInterval = std::chrono::milliseconds(1);

            explicit coordinator_data(std::pmr::memory_resource* res)
                : jobs(res)
                , waiting(res)
                , last_promote(std::chrono::steady_clock::now()) {}

            coordinator_data(const coordinator_data&) = delete;
            coordinator_data& operator=(const coordinator_data&) = delete;

            job_ring jobs;
            job_ring waiting;
            std::chrono::steady_clock::time_point last_promote;
            bool has_wait_sleeper = false;
            std::mutex lock;
            std::condition_variable cv;
        };

        struct worker_data {
            template<typename Scheduler>
            explicit worker_data(Scheduler*) {}
        };

        template<class Coordinator>
        void enqueue(Coordinator* self, job_ptr job) {
            auto& data = cast(self);
            std::unique_lock<std::mutex> guard(data.lock);
            data.jobs.push_back(job);
            guard.unlock();
            data.cv.notify_one();
        }

        template<class Coordinator, class Resumable>
        void central_enqueue(Coordinator* self, Resumable* resumable) {
            enqueue(self, job_ptr(resumable, &scheduler::detail::resume_impl<Resumable>));
        }

        template<class Worker, class Resumable>
        void external_enqueue(Worker* self, Resumable* resumable) {
            enqueue(self->parent(), job_ptr(resumable, &scheduler::detail::resume_impl<Resumable>));
        }

        // No notify: the worker that requeues goes straight back to dequeue(), so the queue gains
        // one job and one awake consumer at once. A sleeper woken for this job would only race
        // that worker for it -- the condvar ping-pong of a requeue. An outside enqueue() still wakes.
        template<class Worker>
        void resume_job_later(Worker* self, job_ptr job) {
            auto& data = cast(self->parent());
            std::unique_lock<std::mutex> guard(data.lock);
            data.jobs.push_back(job);
        }

        // Idle poll (handled == 0): park in the cold waiting ring instead of spinning in the hot FIFO.
        // No notify: the caller immediately loops back into dequeue().
        template<class Worker>
        void resume_job_idle(Worker* self, job_ptr job) {
            auto& data = cast(self->parent());
            std::unique_lock<std::mutex> guard(data.lock);
            data.waiting.push_back(job);
        }

        template<class Worker>
        job_ptr dequeue(Worker* self) {
            auto& data = cast(self->parent());
            std::unique_lock<std::mutex> guard(data.lock);
            for (;;) {
                if (!data.jobs.empty()) {
                    // Check waiting only when non-empty (no clock call on pure active workloads),
                    // and promote once per interval even under sustained load to prevent starvation.
                    if (!data.waiting.empty()) {
                        const auto now = std::chrono::steady_clock::now();
                        if (now >= data.last_promote + coordinator_data::kWaitPollInterval) {
                            promote_waiting_locked(data, now);
                        }
                    }
                    return data.jobs.pop_front();
                }
                if (data.waiting.empty()) {
                    data.cv.wait(guard, [&] { return !data.jobs.empty() || !data.waiting.empty(); });
                    continue;
                }
                const auto now = std::chrono::steady_clock::now();
                const auto deadline = data.last_promote + coordinator_data::kWaitPollInterval;
                if (now >= deadline) {
                    promote_waiting_locked(data, now);
                    continue;
                }
                if (!data.has_wait_sleeper) {
                    data.has_wait_sleeper = true;
                    data.cv.wait_until(guard, deadline, [&] { return !data.jobs.empty() || data.waiting.empty(); });
                    data.has_wait_sleeper = false;
                } else {
                    data.cv.wait(guard, [&] { return !data.jobs.empty() || data.waiting.empty() || !data.has_wait_sleeper; });
                }
            }
        }

        template<class Worker, class UnaryFunction>
        void foreach_resumable(Worker*, UnaryFunction) {}

        template<class Coordinator, class UnaryFunction>
        void foreach_central_resumable(Coordinator* self, UnaryFunction f) {
            auto& data = cast(self);
            std::unique_lock<std::mutex> guard(data.lock);
            while (!data.jobs.empty()) {
                f(data.jobs.pop_front());
            }
            while (!data.waiting.empty()) {
                f(data.waiting.pop_front());
            }
        }

    private:
        static void promote_waiting_locked(coordinator_data& data, std::chrono::steady_clock::time_point now) {
            while (!data.waiting.empty()) {
                data.jobs.push_back(data.waiting.pop_front());
            }
            data.last_promote = now;
        }
    };

}} // namespace actor_zeta::scheduler

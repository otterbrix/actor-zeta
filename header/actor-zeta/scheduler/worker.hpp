#pragma once

#include <cassert>
#include <cstddef>
#include <thread>

#include "actor-zeta/detail/launch_thread.hpp"
#include "job_ptr.hpp"

namespace actor_zeta { namespace scheduler {

    template<class Policy>
    class scheduler_t;

    template<class Policy>
    class worker final {
    public:
        using scheduler_ptr = scheduler_t<Policy>*;
        using policy_data = typename Policy::worker_data;

        worker(size_t worker_id, scheduler_ptr worker_parent,
               const policy_data& init, size_t throughput)
            : max_throughput_(throughput)
            , id_(worker_id)
            , parent_(worker_parent)
            , data_(init) {}

        void start() {
            assert(this_thread_.get_id() == std::thread::id{});
            this_thread_ = actor_zeta::detail::launch_thread("worker", [this] { run(); });
        }

        worker(worker&) = delete;
        worker& operator=(worker&) = delete;
        worker(const worker&) = delete;
        worker& operator=(const worker&) = delete;

        template<typename Resumable>
        void external_enqueue(Resumable* resumable) {
            assert(resumable && "Cannot enqueue null job");
            policy_.external_enqueue(this, resumable);
        }

        scheduler_ptr parent() {
            return parent_;
        }

        size_t id() const {
            return id_;
        }

        std::thread& get_thread() {
            return this_thread_;
        }

        policy_data& data() {
            return data_;
        }

        size_t max_throughput() {
            return max_throughput_;
        }

    private:
        void run() {
            for (;;) {
                if constexpr (requires { policy_.before_dequeue(this); }) {
                    policy_.before_dequeue(this);
                }
                job_ptr job = policy_.dequeue(this);
                if constexpr (requires { policy_.after_dequeue(this, job); }) {
                    policy_.after_dequeue(this, job);
                }
                assert(job && "Dequeued null job");
                policy_.before_resume(this, job);
                auto res = job.resume(max_throughput_);
                if constexpr (requires { policy_.after_resume(this, job, res); }) {
                    policy_.after_resume(this, job, res);
                } else {
                    policy_.after_resume(this, job);
                }
                switch (res) {
                    case resume_result::resume: {
                        // A `resume` that handled nothing -- no message taken, no chain
                        // continued -- is an idle poll on a suspended co_await. Policies that
                        // provide resume_job_idle() park it in a cold waiting ring polled on a
                        // bounded interval so it neither burns a core nor starves active jobs.
                        // Custom policies without resume_job_idle() keep the yield+requeue path.
                        if (res.handled == 0) {
                            if constexpr (requires { policy_.resume_job_idle(this, job); }) {
                                policy_.resume_job_idle(this, job);
                                break;
                            }
                            std::this_thread::yield();
                        }
                        policy_.resume_job_later(this, job);
                        break;
                    }
                    case resume_result::done: {
                        policy_.after_completion(this, job);
                        break;
                    }
                    case resume_result::awaiting: {
                        break;
                    }
                    case resume_result::shutdown: {
                        policy_.after_completion(this, job);
                        policy_.before_shutdown(this);
                        return;
                    }
                }
            }
        }

        size_t max_throughput_;
        std::thread this_thread_;
        size_t id_;
        scheduler_ptr parent_;
        policy_data data_;
        Policy policy_;
    };

}} // namespace actor_zeta::scheduler

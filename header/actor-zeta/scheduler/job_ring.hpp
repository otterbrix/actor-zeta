#pragma once

#include <cassert>
#include <cstddef>
#include <memory_resource>
#include <new>

#include <actor-zeta/scheduler/job_ptr.hpp>

namespace actor_zeta { namespace scheduler {

    // PMR-backed FIFO ring of job_ptr values. Grows by doubling and never shrinks:
    // once warmed up, push_back allocates nothing. Reusable by any scheduler policy.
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

        [[nodiscard]] bool empty() const noexcept { return size == 0; }

        [[nodiscard]] job_ptr front() const noexcept {
            assert(size != 0 && "job_ring::front() on empty ring");
            return jobs[head];
        }

        void push_back(job_ptr job) {
            if (size == capacity) {
                grow();
            }
            new (jobs + (head + size) % capacity) job_ptr(job);
            ++size;
        }

        [[nodiscard]] job_ptr pop_front() noexcept {
            assert(size != 0 && "job_ring::pop_front() on empty ring");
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
            auto* fresh = static_cast<job_ptr*>(
                resource->allocate(bigger * sizeof(job_ptr), alignof(job_ptr)));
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

}} // namespace actor_zeta::scheduler

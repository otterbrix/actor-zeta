#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <stdexcept>
#include <system_error>
#include <thread>

#include <actor-zeta.hpp>
#include <actor-zeta/detail/queue/linked_list.hpp>

using namespace actor_zeta;

namespace {

    struct alignas(64) over_aligned_payload {
        uint64_t a = 0;
        uint64_t b = 0;
    };

    struct list_node : detail::singly_linked<list_node> {
        int value = 0;
        explicit list_node(int v) : value(v) {}
    };

    struct tracking_resource final : std::pmr::memory_resource {
        std::atomic<std::size_t> alloc_bytes{0};
        std::atomic<std::size_t> dealloc_bytes{0};

        void* do_allocate(std::size_t bytes, std::size_t alignment) override {
            alloc_bytes.fetch_add(bytes, std::memory_order_relaxed);
            return std::pmr::new_delete_resource()->allocate(bytes, alignment);
        }

        void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
            dealloc_bytes.fetch_add(bytes, std::memory_order_relaxed);
            std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
        }

        bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
            return this == &other;
        }
    };

    class error_code_value_actor final : public basic_actor<error_code_value_actor> {
    public:
        explicit error_code_value_actor(std::pmr::memory_resource* res)
            : basic_actor<error_code_value_actor>(res) {}

        unique_future<std::error_code> get_code(int v) {
            co_return std::make_error_code(static_cast<std::errc>(v));
        }

        using dispatch_traits = actor_zeta::dispatch_traits<&error_code_value_actor::get_code>;

        behavior_t behavior(mailbox::message* msg) {
            if (msg->command() == msg_id<error_code_value_actor, &error_code_value_actor::get_code>) {
                co_await dispatch(this, &error_code_value_actor::get_code, msg);
            }
        }
    };

    struct base_actor_iface {
        template<typename T>
        using unique_future = actor_zeta::unique_future<T>;
        int base_padding = 0; // keep non-zero offset under multiple inheritance
        unique_future<int> ping(int) { return {}; }
        using dispatch_traits = actor_zeta::dispatch_traits<&base_actor_iface::ping>;
    protected:
        ~base_actor_iface() = default;
    };

    class derived_actor_impl final : public basic_actor<derived_actor_impl>, public base_actor_iface {
    public:
        using basic_actor<derived_actor_impl>::unique_future;

        explicit derived_actor_impl(std::pmr::memory_resource* res)
            : basic_actor<derived_actor_impl>(res) {}

        unique_future<int> ping(int x) { co_return x + 1; }

        using dispatch_traits = actor_zeta::dispatch_traits<&base_actor_iface::ping>;

        behavior_t behavior(mailbox::message* msg) {
            if (msg->command() == msg_id<derived_actor_impl, &base_actor_iface::ping>) {
                co_await dispatch(this, &derived_actor_impl::ping, msg);
            }
        }
    };

#ifdef __cpp_exceptions
    struct counted_thrower {
        static inline int alive = 0;
        bool should_throw = false;

        explicit counted_thrower(bool t) : should_throw(t) { ++alive; }
        counted_thrower(const counted_thrower& o) : should_throw(o.should_throw) {
            if (should_throw) {
                throw std::runtime_error("copy boom");
            }
            ++alive;
        }
        counted_thrower(counted_thrower&& o) : should_throw(o.should_throw) {
            if (should_throw) {
                throw std::runtime_error("move boom");
            }
            ++alive;
        }
        ~counted_thrower() { --alive; }
    };
#endif

    struct profiling_policy : scheduler::work_sharing {
        struct coordinator_data : scheduler::work_sharing::coordinator_data {
            using scheduler::work_sharing::coordinator_data::coordinator_data;
            std::atomic<int> before_dq{0};
            std::atomic<int> after_dq{0};
            std::atomic<int> after_res_with_info{0};
            std::atomic<int> idle_calls{0};
        };
        struct worker_data {
            template<class S> explicit worker_data(S*) {}
        };
        template<class W> void before_dequeue(W* w) { w->parent()->data().before_dq.fetch_add(1, std::memory_order_relaxed); }
        template<class W> void after_dequeue(W* w, scheduler::job_ptr) { w->parent()->data().after_dq.fetch_add(1, std::memory_order_relaxed); }
        template<class W> void after_resume(W* w, scheduler::job_ptr, scheduler::resume_info) {
            w->parent()->data().after_res_with_info.fetch_add(1, std::memory_order_relaxed);
        }
        template<class W> void resume_job_idle(W* w, scheduler::job_ptr j) {
            w->parent()->data().idle_calls.fetch_add(1, std::memory_order_relaxed);
            scheduler::work_sharing::resume_job_idle(w, j);
        }
    };

} // namespace

TEST_CASE("rtt handles C-string literal decay without aborting") {
    auto* res = std::pmr::get_default_resource();
    detail::rtt r(res, "hi");
    REQUIRE(r.size() == 1);
    REQUIRE(std::strcmp(r.get<const char*>(0), "hi") == 0);
}

TEST_CASE("rtt handles over-aligned types cleanly") {
    tracking_resource res;
    {
        detail::rtt r(&res, over_aligned_payload{42, 99}, int{7});
        REQUIRE(r.size() == 2);
        auto& p = r.get<over_aligned_payload>(0);
        REQUIRE((reinterpret_cast<std::uintptr_t>(&p) % alignof(over_aligned_payload)) == 0);
        REQUIRE(p.a == 42);
        REQUIRE(p.b == 99);
        REQUIRE(r.get<int>(1) == 7);
    }
    REQUIRE(res.alloc_bytes.load() == res.dealloc_bytes.load());
}

#ifdef __cpp_exceptions
TEST_CASE("rtt cleans up prior elements and frees buffer when argument ctor throws") {
    tracking_resource res;
    counted_thrower::alive = 0;
    {
        counted_thrower ok(false);
        counted_thrower bad(true);
        REQUIRE_THROWS_AS(detail::rtt(&res, ok, bad), std::runtime_error);
    }
    REQUIRE(counted_thrower::alive == 0);
    REQUIRE(res.alloc_bytes.load() == res.dealloc_bytes.load());
}
#endif

TEST_CASE("message(resource) initializes command_ to zero") {
    auto* res = std::pmr::get_default_resource();
    mailbox::message msg(res);
    REQUIRE(msg.command() == 0);
    static_assert(sizeof(mailbox::message) <= 80);
}

TEST_CASE("make_message fuses BlockHdr + message + rtt into one allocation (2 total)") {
    struct counting_resource final : std::pmr::memory_resource {
        std::size_t allocs = 0;
        std::size_t deallocs = 0;
        std::size_t alloc_bytes = 0;
        std::size_t dealloc_bytes = 0;

        void* do_allocate(std::size_t bytes, std::size_t alignment) override {
            ++allocs;
            alloc_bytes += bytes;
            return std::pmr::new_delete_resource()->allocate(bytes, alignment);
        }
        void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
            ++deallocs;
            dealloc_bytes += bytes;
            std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
        }
        bool do_is_equal(const std::pmr::memory_resource& o) const noexcept override { return this == &o; }
    } res;

    {
        auto [msg, fut] = detail::make_message<int>(&res, mailbox::make_message_id(1), over_aligned_payload{11, 22}, int{7});
        REQUIRE(res.allocs == 2); // 1 shared_state + 1 fused BlockHdr+message+rtt
        auto& p = msg->body().get<over_aligned_payload>(0);
        REQUIRE((reinterpret_cast<std::uintptr_t>(&p) % alignof(over_aligned_payload)) == 0);
        REQUIRE(p.a == 11);
        REQUIRE(p.b == 22);
        REQUIRE(msg->body().get<int>(1) == 7);
    }
    REQUIRE(res.allocs == res.deallocs);
    REQUIRE(res.alloc_bytes == res.dealloc_bytes);
}

TEST_CASE("unique_future<std::error_code> returns error_code as value") {
    auto* res = std::pmr::get_default_resource();
    auto actor = spawn<error_code_value_actor>(res);
    auto [needs_sched, f] = send(actor.get(), &error_code_value_actor::get_code,
                                 static_cast<int>(std::errc::timed_out));
    REQUIRE(needs_sched);
    auto r = actor->resume(1);
    REQUIRE(r.result == scheduler::resume_result::awaiting);
    REQUIRE(f.is_ready());
    REQUIRE(!f.failed());
    REQUIRE(std::move(f).take_ready() == std::make_error_code(std::errc::timed_out));
}

#ifndef NDEBUG
TEST_CASE("send(derived_ptr, &Base::method) stamps most-derived target_ in Debug") {
    auto* res = std::pmr::get_default_resource();
    auto actor = spawn<derived_actor_impl>(res);
    auto [needs_sched, f] = send(actor.get(), &base_actor_iface::ping, 10);
    REQUIRE(needs_sched);
    REQUIRE(f.internal_state()->target_ == static_cast<const void*>(actor.get()));
    REQUIRE(actor->resume(1).result == scheduler::resume_result::awaiting);
    REQUIRE(f.is_ready());
    REQUIRE(!f.failed());
    REQUIRE(std::move(f).take_ready() == 11);
}
#endif

TEST_CASE("linked_list::back compiles and returns the tail node") {
    detail::linked_list<list_node> list;
    list.push_back(new list_node(1));
    list.push_back(new list_node(2));
    list.push_back(new list_node(3));
    REQUIRE(list.back()->value == 3);
}

TEST_CASE("scheduler_t lifecycle guards handle stop before start, double stop, and 0 workers") {
    auto* res = std::pmr::get_default_resource();

    scheduler::sharing_scheduler unstarted(res, 2, 10);
    unstarted.stop();
    unstarted.stop();

    scheduler::sharing_scheduler zero_workers(res, 0, 10);
    zero_workers.start();
    zero_workers.stop();
    zero_workers.stop();

    scheduler::sharing_scheduler normal(res, 2, 10);
    normal.start();
    REQUIRE(normal.worker_by_id(0) != nullptr);
    REQUIRE(normal.worker_by_id(1) != nullptr);
    normal.stop();
    normal.stop();
}

TEST_CASE("address_t swap is noexcept and move assignment swaps") {
    static_assert(noexcept(std::declval<actor::address_t&>().swap(std::declval<actor::address_t&>())));
    auto* res = std::pmr::get_default_resource();
    auto actor = spawn<error_code_value_actor>(res);
    auto a = actor->address();
    auto b = actor::address_t::empty_address();
    b = std::move(a);
    REQUIRE(static_cast<bool>(b));
    REQUIRE(!static_cast<bool>(a));
}

#ifdef __cpp_exceptions
namespace {
    struct failing_nth_resource final : std::pmr::memory_resource {
        std::size_t fail_on = 0;
        std::size_t alloc_count = 0;
        std::size_t alloc_bytes = 0;
        std::size_t dealloc_bytes = 0;

        explicit failing_nth_resource(std::size_t n) : fail_on(n) {}

        void* do_allocate(std::size_t bytes, std::size_t alignment) override {
            if (++alloc_count == fail_on) {
                throw std::bad_alloc{};
            }
            alloc_bytes += bytes;
            return std::pmr::new_delete_resource()->allocate(bytes, alignment);
        }

        void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
            dealloc_bytes += bytes;
            std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
        }

        bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
            return this == &other;
        }
    };

    struct throwing_obj {
        throwing_obj() { throw std::runtime_error("ctor boom"); }
    };

    class throwing_actor final : public basic_actor<throwing_actor> {
    public:
        explicit throwing_actor(std::pmr::memory_resource* res)
            : basic_actor<throwing_actor>(res) {
            throw std::runtime_error("actor ctor boom");
        }
        unique_future<void> noop() { co_return; }
        using dispatch_traits = actor_zeta::dispatch_traits<&throwing_actor::noop>;
        behavior_t behavior(mailbox::message*) { co_return; }
    };
} // namespace

TEST_CASE("scheduler_t::start rolls back cleanly when allocation throws") {
    // Fail on the 2nd allocation (after workers_ array allocation, inside allocate_ptr loop).
    failing_nth_resource res(2);
    {
        scheduler::sharing_scheduler sched(&res, 4, 10);
        REQUIRE_THROWS_AS(sched.start(), std::bad_alloc);
        sched.stop(); // must be safe after failed start
    }
    REQUIRE(res.alloc_bytes == res.dealloc_bytes);
}

TEST_CASE("pmr::allocate_ptr and spawn release buffer when constructor throws") {
    tracking_resource res;
    REQUIRE_THROWS_AS(pmr::allocate_ptr<throwing_obj>(&res), std::runtime_error);
    REQUIRE(res.alloc_bytes.load() == res.dealloc_bytes.load());

    REQUIRE_THROWS_AS(spawn<throwing_actor>(&res), std::runtime_error);
    REQUIRE(res.alloc_bytes.load() == res.dealloc_bytes.load());
}
#endif

TEST_CASE("work_sharing hands off waiting timer when sleeper wakes for external job") {
    auto* res = std::pmr::get_default_resource();
    scheduler::sharing_scheduler sched(res, 2, 10);
    sched.start();

    struct waiting_job {
        std::atomic<int> polls{0};
        std::atomic<bool> release{false};
        std::atomic<bool> done{false};

        scheduler::resume_info resume(size_t) {
            polls.fetch_add(1, std::memory_order_release);
            if (release.load(std::memory_order_acquire)) {
                done.store(true, std::memory_order_release);
                return {scheduler::resume_result::awaiting, 1};
            }
            return {scheduler::resume_result::resume, 0};
        }
    } waiter;

    struct blocking_job {
        waiting_job* target;
        std::atomic<bool> ok{false};
        std::atomic<bool> finished{false};

        scheduler::resume_info resume(size_t) {
            const int before = target->polls.load(std::memory_order_acquire);
            target->release.store(true, std::memory_order_release);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
            while (std::chrono::steady_clock::now() < deadline) {
                if (target->done.load(std::memory_order_acquire) &&
                    target->polls.load(std::memory_order_acquire) > before) {
                    ok.store(true, std::memory_order_release);
                    break;
                }
                std::this_thread::yield();
            }
            finished.store(true, std::memory_order_release);
            return {scheduler::resume_result::awaiting, 1};
        }
    } blocker{&waiter};

    sched.enqueue(&waiter);
    while (waiter.polls.load(std::memory_order_acquire) == 0) {
        std::this_thread::yield();
    }
    // Give W1 time to enter wait_until and W2 time to park in cv.wait.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    sched.enqueue(&blocker);
    while (!blocker.finished.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    sched.stop();
    REQUIRE(blocker.ok.load(std::memory_order_acquire));
}

TEST_CASE("work_sharing wakes sibling worker when promotion leaves multiple jobs") {
    auto* res = std::pmr::get_default_resource();
    scheduler::sharing_scheduler sched(res, 2, 10);
    sched.start();

    struct pair_state {
        std::atomic<bool> go{false};
        std::atomic<bool> a_entered{false};
        std::atomic<bool> b_entered{false};
        std::atomic<bool> both_concurrent{false};
    } st;

    struct pair_job {
        pair_state* s;
        bool is_a;

        scheduler::resume_info resume(size_t) {
            if (!s->go.load(std::memory_order_acquire)) {
                return {scheduler::resume_result::resume, 0};
            }
            if (is_a) {
                s->a_entered.store(true, std::memory_order_release);
            } else {
                s->b_entered.store(true, std::memory_order_release);
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
            while (std::chrono::steady_clock::now() < deadline) {
                if (s->a_entered.load(std::memory_order_acquire) &&
                    s->b_entered.load(std::memory_order_acquire)) {
                    s->both_concurrent.store(true, std::memory_order_release);
                    break;
                }
                std::this_thread::yield();
            }
            return {scheduler::resume_result::awaiting, 1};
        }
    } job_a{&st, true}, job_b{&st, false};

    sched.enqueue(&job_a);
    sched.enqueue(&job_b);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    st.go.store(true, std::memory_order_release);

    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < end &&
           !st.both_concurrent.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    sched.stop();
    REQUIRE(st.both_concurrent.load(std::memory_order_acquire));
}

TEST_CASE("rtt allocator-extended move allows moved-from source") {
    auto* res = std::pmr::get_default_resource();
    detail::rtt src(res, int{42});
    detail::rtt moved_to(std::move(src));
    detail::rtt from_empty(std::allocator_arg, res, std::move(src));
    REQUIRE(from_empty.empty());
    REQUIRE(moved_to.get<int>(0) == 42);
}

TEST_CASE("cooperative cancellation token via state_flags::cancel_requested") {
    auto* res = std::pmr::get_default_resource();
    static_assert(sizeof(detail::shared_state<void>) ==
#if defined(__cpp_exceptions) && !defined(NDEBUG)
                  56
#elif defined(__cpp_exceptions) || !defined(NDEBUG)
                  48
#else
                  40
#endif
    );

    unique_future<int> empty;
    empty.request_cancel(); // safe no-op on empty future

    promise<int> p(res);
    auto f = p.get_future();
    REQUIRE(!p.is_cancelled());
    f.request_cancel();
    REQUIRE(p.is_cancelled());
    p.error(std::make_error_code(std::errc::operation_canceled));
    REQUIRE(f.is_ready());
    REQUIRE(f.failed());
    REQUIRE(f.error() == std::make_error_code(std::errc::operation_canceled));
}

TEST_CASE("custom profiling policy hooks receive resume_info and dequeue events") {
    auto* res = std::pmr::get_default_resource();
    scheduler::scheduler_t<profiling_policy> sched(res, 1, 10);
    sched.start();

    struct one_shot {
        std::atomic<int> count{0};
        scheduler::resume_info resume(size_t) {
            if (count.fetch_add(1, std::memory_order_acq_rel) == 0) {
                return {scheduler::resume_result::resume, 0};
            }
            return {scheduler::resume_result::awaiting, 1};
        }
    } job;
    sched.enqueue(&job);
    while (job.count.load(std::memory_order_acquire) < 2) {
        std::this_thread::yield();
    }
    sched.stop();

    REQUIRE(sched.data().before_dq.load() >= 2);
    REQUIRE(sched.data().after_dq.load() >= 2);
    REQUIRE(sched.data().after_res_with_info.load() >= 2);
    REQUIRE(sched.data().idle_calls.load() >= 1);
}

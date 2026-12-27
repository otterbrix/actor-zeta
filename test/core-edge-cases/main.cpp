#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <stdexcept>
#include <system_error>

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
    REQUIRE(!static_cast<bool>(msg));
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

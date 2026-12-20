#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>

#include <actor-zeta/detail/future.hpp>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include <memory_resource>
#include <system_error>
#include <coroutine>

namespace {
    // Which side of the Last-One-Out race the current thread is playing. The
    // tracking resources below stamp it into the iteration's role slot on every
    // deallocation, which is what makes release_promise()'s self-report
    // CHECKABLE: "I deallocated" must coincide with "this thread deallocated".
    // Without the attribution, any assertion on the counter is vacuous -- a
    // release_promise() hard-coded to `return true` would satisfy it.
    thread_local int tls_release_role = 0;   // 1 = promise side, 2 = future side
    constexpr int role_promise = 1;
    constexpr int role_future = 2;
} // namespace


using namespace actor_zeta;
using namespace actor_zeta::detail;

TEST_CASE("state_flags: basic flag values should exist") {
    REQUIRE(state_flags::empty == 0b0000'0000);
    REQUIRE(state_flags::value_set == 0b0000'0001);
    REQUIRE(state_flags::error_set == 0b0000'0010);
    REQUIRE(state_flags::consumed == 0b0000'0100);
    REQUIRE(state_flags::promise_released == 0b0000'1000);
    REQUIRE(state_flags::future_released == 0b0001'0000);
}

TEST_CASE("state_flags: composite masks") {
    REQUIRE(state_flags::result_set == (state_flags::value_set | state_flags::error_set));
}

TEST_CASE("state_flags: flags are non-overlapping") {
    REQUIRE((state_flags::value_set & state_flags::error_set) == 0);
    REQUIRE((state_flags::value_set & state_flags::promise_released) == 0);
    REQUIRE((state_flags::value_set & state_flags::future_released) == 0);
    REQUIRE((state_flags::error_set & state_flags::promise_released) == 0);
    REQUIRE((state_flags::promise_released & state_flags::future_released) == 0);
}

TEST_CASE("shared_state<int>: initial state") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    REQUIRE(state->flags_.load() == state_flags::empty);
    REQUIRE_FALSE(state->is_ready());
    REQUIRE_FALSE(state->has_result());
    REQUIRE_FALSE(state->has_error());
    REQUIRE(state->continuation_.load() == nullptr);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}

TEST_CASE("shared_state<int>: set_value") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    state->set_value(42);

    REQUIRE(state->has_result());
    REQUIRE_FALSE(state->has_error());
    REQUIRE_FALSE(state->is_ready());  // is_ready() is promise_released, not the value
    REQUIRE(state->get_value() == 42);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    REQUIRE(state->is_ready());

    state->release_future();  // last one out: deallocates
}

TEST_CASE("shared_state<int>: take_value") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    state->set_value(123);

    int value = state->take_value();
    REQUIRE(value == 123);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}

TEST_CASE("shared_state<int>: set_error") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    auto ec = std::make_error_code(std::errc::operation_canceled);
    state->set_error(ec);

    REQUIRE(state->has_result());  // result_set includes error_set
    REQUIRE(state->has_error());
    REQUIRE(state->get_error() == ec);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}

TEST_CASE("shared_state<void>: initial state") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<void>(resource);

    REQUIRE(state->flags_.load() == state_flags::empty);
    REQUIRE_FALSE(state->is_ready());
    REQUIRE_FALSE(state->has_result());

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}

TEST_CASE("shared_state<void>: set_value") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<void>(resource);

    state->set_value();

    REQUIRE(state->has_result());
    REQUIRE_FALSE(state->is_ready());

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    REQUIRE(state->is_ready());

    state->release_future();
}

TEST_CASE("Last-One-Out: promise releases first") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    state->set_value(42);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);

    // The future has not released, so the state is still alive and readable.
    REQUIRE(state->is_ready());
    REQUIRE(state->has_result());
    REQUIRE(state->get_value() == 42);

    state->release_future();
    // State is now deallocated — no access!
}

TEST_CASE("Last-One-Out: future releases first") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    state->set_value(99);

    state->release_future();

    // The promise has not released, so the state is still alive and readable.
    REQUIRE_FALSE(state->is_ready());  // promise not released yet
    REQUIRE(state->has_result());

    // The future already released, so THIS call is the Last-One-Out and must say so.
    const bool deallocated = state->release_promise();
    REQUIRE(deallocated);
    // State is now deallocated — no access!
}

TEST_CASE("is_ready checks promise_released, has_result checks value/error") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    REQUIRE_FALSE(state->is_ready());
    REQUIRE_FALSE(state->has_result());

    state->set_value(42);
    REQUIRE_FALSE(state->is_ready());
    REQUIRE(state->has_result());

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    REQUIRE(state->is_ready());
    REQUIRE(state->has_result());

    state->release_future();
}

TEST_CASE("shared_state: continuation atomic operations") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    REQUIRE(state->continuation_.load() == nullptr);

    // The awaiter's CAS, then the producer's exchange.
    std::coroutine_handle<> dummy_handle = std::noop_coroutine();

    std::coroutine_handle<> expected = nullptr;
    bool cas_success = state->continuation_.compare_exchange_strong(
        expected, dummy_handle,
        std::memory_order_acq_rel, std::memory_order_acquire);

    REQUIRE(cas_success);
    REQUIRE(state->continuation_.load() == dummy_handle);

    auto cont = state->continuation_.exchange(nullptr, std::memory_order_acq_rel);
    REQUIRE(cont == dummy_handle);
    REQUIRE(state->continuation_.load() == nullptr);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}

TEST_CASE("shared_state: double CAS detects double-await") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<int>(resource);

    std::coroutine_handle<> handle1 = std::noop_coroutine();
    std::coroutine_handle<> handle2 = std::noop_coroutine();

    std::coroutine_handle<> expected1 = nullptr;
    bool cas1 = state->continuation_.compare_exchange_strong(
        expected1, handle1,
        std::memory_order_acq_rel, std::memory_order_acquire);
    REQUIRE(cas1);

    std::coroutine_handle<> expected2 = nullptr;
    bool cas2 = state->continuation_.compare_exchange_strong(
        expected2, handle2,
        std::memory_order_acq_rel, std::memory_order_acquire);
    REQUIRE_FALSE(cas2);
    REQUIRE(expected2 == handle1);  // expected updated to current value

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}

TEST_CASE("shared_state: concurrent set_value and release") {
    constexpr int NUM_ITERATIONS = 10000;
    std::atomic<int> deallocation_count{0};

    struct tracking_resource : std::pmr::memory_resource {
        std::pmr::memory_resource* upstream_;
        std::atomic<int>* counter_;
        std::atomic<int>* role_;

        tracking_resource(std::pmr::memory_resource* up, std::atomic<int>* c, std::atomic<int>* r)
            : upstream_(up), counter_(c), role_(r) {}

        void* do_allocate(std::size_t bytes, std::size_t align) override {
            return upstream_->allocate(bytes, align);
        }

        void do_deallocate(void* p, std::size_t bytes, std::size_t align) override {
            counter_->fetch_add(1, std::memory_order_relaxed);
            role_->store(tls_release_role, std::memory_order_release);
            upstream_->deallocate(p, bytes, align);
        }

        bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
            return this == &other;
        }
    };

    std::atomic<int> dealloc_role{0};
    tracking_resource resource(std::pmr::get_default_resource(), &deallocation_count, &dealloc_role);

    // release_promise() reports whether THIS call deallocated the state. The two
    // releases genuinely race, so no per-iteration OUTCOME is assertable -- but
    // the ATTRIBUTION is: whichever side the resource saw deallocate must be the
    // side whose self-report said so. Counting mismatches and asserting zero
    // after the loop is what a release_promise() hard-coded to `return true`
    // fails -- it would claim every iteration the future side actually won.
    int promise_won = 0;
    int attribution_mismatches = 0;

    for (int i = 0; i < NUM_ITERATIONS; ++i) {
        auto* state = allocate_shared_state<int>(&resource);

        dealloc_role.store(0, std::memory_order_release);
        std::atomic<bool> promise_claimed{false};

        std::thread t1([state, i, &promise_claimed]() {
            tls_release_role = role_promise;
            state->set_value(int(i));
            promise_claimed.store(state->release_promise(), std::memory_order_release);
        });

        std::thread t2([state]() {
            tls_release_role = role_future;
            while (!state->has_result()) {
                std::this_thread::yield();
            }
            state->release_future();
        });

        t1.join();
        t2.join();

        const bool claimed = promise_claimed.load(std::memory_order_acquire);
        const int  who     = dealloc_role.load(std::memory_order_acquire);
        if (claimed) {
            ++promise_won;
        }
        if (claimed != (who == role_promise)) {
            ++attribution_mismatches;
        }
    }

    REQUIRE(deallocation_count.load() == NUM_ITERATIONS);
    REQUIRE(attribution_mismatches == 0);
    // Sanity: the promise cannot have won more iterations than there were.
    REQUIRE(promise_won <= NUM_ITERATIONS);
}

TEST_CASE("shared_state: concurrent release_promise and release_future") {
    constexpr int NUM_ITERATIONS = 10000;
    std::atomic<int> deallocation_count{0};

    struct tracking_resource : std::pmr::memory_resource {
        std::pmr::memory_resource* upstream_;
        std::atomic<int>* counter_;
        std::atomic<int>* role_;

        tracking_resource(std::pmr::memory_resource* up, std::atomic<int>* c, std::atomic<int>* r)
            : upstream_(up), counter_(c), role_(r) {}

        void* do_allocate(std::size_t bytes, std::size_t align) override {
            return upstream_->allocate(bytes, align);
        }

        void do_deallocate(void* p, std::size_t bytes, std::size_t align) override {
            counter_->fetch_add(1, std::memory_order_relaxed);
            role_->store(tls_release_role, std::memory_order_release);
            upstream_->deallocate(p, bytes, align);
        }

        bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
            return this == &other;
        }
    };

    std::atomic<int> dealloc_role{0};
    tracking_resource resource(std::pmr::get_default_resource(), &deallocation_count, &dealloc_role);

    // Same shape as above: latch release_promise()'s answer, assert after the
    // join -- a Catch2 macro fired from inside a thread is itself a data race.
    int promise_won = 0;
    int attribution_mismatches = 0;

    for (int i = 0; i < NUM_ITERATIONS; ++i) {
        auto* state = allocate_shared_state<int>(&resource);
        state->set_value(int(i));

        dealloc_role.store(0, std::memory_order_release);
        std::atomic<bool> promise_claimed{false};

        std::thread t1([state, &promise_claimed]() {
            tls_release_role = role_promise;
            promise_claimed.store(state->release_promise(), std::memory_order_release);
        });

        std::thread t2([state]() {
            tls_release_role = role_future;
            state->release_future();
        });

        t1.join();
        t2.join();

        const bool claimed = promise_claimed.load(std::memory_order_acquire);
        const int  who     = dealloc_role.load(std::memory_order_acquire);
        if (claimed) {
            ++promise_won;
        }
        if (claimed != (who == role_promise)) {
            ++attribution_mismatches;
        }
    }

    // Exactly one deallocation per state — Last-One-Out guarantee
    REQUIRE(deallocation_count.load() == NUM_ITERATIONS);
    REQUIRE(attribution_mismatches == 0);
    // Sanity: the promise cannot have won more iterations than there were.
    REQUIRE(promise_won <= NUM_ITERATIONS);
}

namespace {
    // Counts deallocations; the producer/consumer attribution rides tls_release_role.
    struct finalize_tracking_resource final : std::pmr::memory_resource {
        std::atomic<long> live{0};
        std::atomic<long> freed_by_promise{0};
        std::atomic<long> freed_by_future{0};

        void* do_allocate(std::size_t bytes, std::size_t align) override {
            live.fetch_add(1, std::memory_order_relaxed);
            return std::pmr::get_default_resource()->allocate(bytes, align);
        }
        void do_deallocate(void* p, std::size_t bytes, std::size_t align) override {
            live.fetch_sub(1, std::memory_order_relaxed);
            (tls_release_role == role_promise ? freed_by_promise : freed_by_future)
                .fetch_add(1, std::memory_order_relaxed);
            std::pmr::get_default_resource()->deallocate(p, bytes, align);
        }
        bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
            return this == &other;
        }
    };

    // promise<T>::settle(), the producer's exit: finalizing, release, then clear finalizing.
    // Returns true when this side deallocated.
    template<typename T>
    bool settle_like_promise(shared_state<T>* state) {
        state->flags_.fetch_or(state_flags::promise_finalizing, std::memory_order_release);
        if (state->release_promise()) {
            return true;
        }
        return !state->try_complete_finalize();
    }
} // namespace

TEST_CASE("shared_state: try_complete_finalize decides on the flags it clears") {
    finalize_tracking_resource resource;
    tls_release_role = role_promise;

    SECTION("future already released: the finalizer deallocates and answers false") {
        auto* state = allocate_shared_state<int>(&resource);
        state->set_value(1);
        state->flags_.fetch_or(state_flags::promise_finalizing | state_flags::promise_released |
                                   state_flags::consumed | state_flags::future_released,
                               std::memory_order_acq_rel);
        REQUIRE_FALSE(state->try_complete_finalize());
        REQUIRE(resource.live.load() == 0);
        REQUIRE(resource.freed_by_promise.load() == 1);
    }

    SECTION("consumer still holds the future, value taken: finalizing clears, the consumer frees") {
        auto* state = allocate_shared_state<int>(&resource);
        state->set_value(2);
        state->flags_.fetch_or(state_flags::promise_finalizing, std::memory_order_release);
        REQUIRE_FALSE(state->release_promise());
        REQUIRE(state->take_value() == 2);   // sets consumed -- the bit the old CAS lost to
        REQUIRE(state->try_complete_finalize());
        REQUIRE((state->flags_.load() & state_flags::promise_finalizing) == 0);
        REQUIRE(resource.live.load() == 1);

        tls_release_role = role_future;
        state->release_future();
        REQUIRE(resource.live.load() == 0);
        REQUIRE(resource.freed_by_future.load() == 1);
    }
}

// The consumer takes the value and drops its future WHILE the producer is finalizing: the
// window where the old check-then-clear finalize let both sides leave without deallocating.
// The window is a few instructions, so this does not reliably fail on the old code; it
// guards the invariant (each state freed exactly once, by the side that says it did) under
// ASan/TSan, on the real settle path, with no seam in the header.
TEST_CASE("shared_state: settle racing take_value and release_future frees each state once") {
    constexpr long NUM_ITERATIONS = 200000;
    finalize_tracking_resource resource;

    std::atomic<shared_state<int>*> slot{nullptr};
    std::atomic<long> published{0};
    std::atomic<long> consumed{0};
    long promise_said_freed = 0;

    std::thread consumer([&] {
        tls_release_role = role_future;
        for (long i = 1; i <= NUM_ITERATIONS; ++i) {
            while (published.load(std::memory_order_acquire) < i) {
            }
            auto* state = slot.load(std::memory_order_acquire);
            while (!state->is_ready()) {   // take_ready()'s precondition
            }
            (void)state->take_value();
            state->release_future();       // ~unique_future
            consumed.store(i, std::memory_order_release);
        }
    });

    tls_release_role = role_promise;
    for (long i = 1; i <= NUM_ITERATIONS; ++i) {
        auto* state = allocate_shared_state<int>(&resource);
        state->set_value(static_cast<int>(i));
        slot.store(state, std::memory_order_release);
        published.store(i, std::memory_order_release);
        if (settle_like_promise(state)) {
            ++promise_said_freed;
        }
        while (consumed.load(std::memory_order_acquire) < i) {
        }
    }
    consumer.join();

    REQUIRE(resource.live.load() == 0);
    REQUIRE(resource.freed_by_promise.load() + resource.freed_by_future.load() == NUM_ITERATIONS);
    REQUIRE(resource.freed_by_promise.load() == promise_said_freed);
}

TEST_CASE("shared_state: memory ordering - value visible after has_result") {
    constexpr int NUM_ITERATIONS = 10000;

    for (int i = 0; i < NUM_ITERATIONS; ++i) {
        auto* resource = std::pmr::get_default_resource();
        auto* state = allocate_shared_state<int>(resource);

        std::atomic<bool> writer_done{false};
        std::atomic<bool> reader_done{false};
        std::atomic<int> read_value{-1};

        std::thread writer([state, i, &writer_done]() {
            state->set_value(int(i));
            writer_done.store(true, std::memory_order_release);
        });

        std::thread reader([state, &reader_done, &read_value]() {
            while (!state->has_result()) {
                std::this_thread::yield();
            }
            // The value must be visible: set_value() releases, has_result() acquires.
            read_value.store(state->get_value(), std::memory_order_relaxed);
            reader_done.store(true, std::memory_order_release);
        });

        writer.join();
        reader.join();

        REQUIRE(read_value.load() == i);

        const bool deallocated = state->release_promise();
        REQUIRE_FALSE(deallocated);
        state->release_future();
    }
}

TEST_CASE("static assertions: lock-free atomics") {
    STATIC_REQUIRE(std::atomic<std::uint8_t>::is_always_lock_free);

    if constexpr (std::atomic<std::coroutine_handle<>>::is_always_lock_free) {
        SUCCEED("coroutine_handle atomic is lock-free");
    } else {
        WARN("coroutine_handle atomic is NOT lock-free on this platform");
    }
}

TEST_CASE("shared_state<string>: non-trivial type") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<std::string>(resource);

    std::string test_value = "Hello, World! This is a test string.";
    state->set_value(std::string(test_value));

    REQUIRE(state->has_result());
    REQUIRE(state->get_value() == test_value);

    std::string taken = state->take_value();
    REQUIRE(taken == test_value);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}

TEST_CASE("shared_state<vector>: container type") {
    auto* resource = std::pmr::get_default_resource();
    auto* state = allocate_shared_state<std::vector<int>>(resource);

    std::vector<int> test_value = {1, 2, 3, 4, 5};
    state->set_value(std::vector<int>(test_value));

    REQUIRE(state->has_result());
    REQUIRE(state->get_value() == test_value);

    const bool deallocated = state->release_promise();
    REQUIRE_FALSE(deallocated);
    state->release_future();
}
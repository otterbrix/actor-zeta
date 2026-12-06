#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>

#include <actor-zeta/actor/dispatch.hpp>
#include <actor-zeta.hpp>
#include <actor-zeta/scheduler/resumable.hpp>

class test_actor final : public actor_zeta::basic_actor<test_actor> {
public:
    explicit test_actor(std::pmr::memory_resource* ptr)
        : actor_zeta::basic_actor<test_actor>(ptr) {
    }

    actor_zeta::unique_future<void> test() {
        ++processed_count_;
        co_return;
    }

    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message* msg) {
        if (msg->command() == actor_zeta::msg_id<test_actor, &test_actor::test>) {
            co_await dispatch(this, &test_actor::test, msg);
        }
    }

    size_t processed_count() const { return processed_count_; }

    using dispatch_traits = actor_zeta::dispatch_traits<&test_actor::test>;

private:
    size_t processed_count_ = 0;
};

// Awaits two gates, one after the other: each settled gate lets one step move the chain on.
class gate_actor final : public actor_zeta::basic_actor<gate_actor> {
public:
    explicit gate_actor(std::pmr::memory_resource* ptr)
        : actor_zeta::basic_actor<gate_actor>(ptr) {
    }

    actor_zeta::unique_future<void> wait_two() {
        auto first = std::move(first_);
        auto second = std::move(second_);
        co_await std::move(first);
        co_await std::move(second);
        co_return;
    }

    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message* msg) {
        if (msg->command() == actor_zeta::msg_id<gate_actor, &gate_actor::wait_two>) {
            co_await dispatch(this, &gate_actor::wait_two, msg);
        }
    }

    using dispatch_traits = actor_zeta::dispatch_traits<&gate_actor::wait_two>;

    actor_zeta::unique_future<void> first_;
    actor_zeta::unique_future<void> second_;
};

TEST_CASE("resume_info - basic structure") {
    SECTION("Default constructor") {
        actor_zeta::scheduler::resume_info info;
        REQUIRE(info.result == actor_zeta::scheduler::resume_result::done);
        REQUIRE(info.handled == 0);
    }

    SECTION("Parameterized constructor") {
        actor_zeta::scheduler::resume_info info(actor_zeta::scheduler::resume_result::resume, 42);
        REQUIRE(info.result == actor_zeta::scheduler::resume_result::resume);
        REQUIRE(info.handled == 42);
    }

    SECTION("Implicit conversion to resume_result") {
        actor_zeta::scheduler::resume_info info(actor_zeta::scheduler::resume_result::awaiting, 10);
        actor_zeta::scheduler::resume_result result = info;
        REQUIRE(result == actor_zeta::scheduler::resume_result::awaiting);
    }
}

TEST_CASE("resume_info - actor returns correct message count") {
    auto* resource =std::pmr::get_default_resource();
    auto actor = actor_zeta::spawn<test_actor>(resource);

    SECTION("Single message") {
        auto [needs_sched, fut] = actor_zeta::send(actor.get(), &test_actor::test);

        auto info = actor->resume(100);
        // Future is ready after resume() - no need to call get()
        REQUIRE(info.handled == 1);
        REQUIRE(actor->processed_count() == 1);
    }

    SECTION("Multiple messages") {
        std::vector<test_actor::template unique_future<void>> futures;
        for (int i = 0; i < 5; ++i) {
            auto [needs_sched, future] = actor_zeta::send(actor.get(), &test_actor::test);
            futures.push_back(std::move(future));
        }

        auto info = actor->resume(100);
        // Futures are ready after resume() - no need to call get()
        REQUIRE(info.handled == 5);
        REQUIRE(actor->processed_count() == 5);
    }

    SECTION("Throughput limit respected") {
        std::vector<test_actor::template unique_future<void>> futures;
        for (int i = 0; i < 10; ++i) {
            auto [needs_sched, future] = actor_zeta::send(actor.get(), &test_actor::test);
            futures.push_back(std::move(future));
        }

        auto info = actor->resume(3);
        REQUIRE(info.handled == 3);
        REQUIRE(actor->processed_count() == 3);
        REQUIRE(info.result == actor_zeta::scheduler::resume_result::resume);

        // Resume again
        auto info2 = actor->resume(3);
        REQUIRE(info2.handled == 3);
        REQUIRE(actor->processed_count() == 6);

        // Futures are ready after resume() - destructor will clean up
    }
}

TEST_CASE("resume_info - backward compatibility with switch") {
    auto* resource =std::pmr::get_default_resource();
    auto actor = actor_zeta::spawn<test_actor>(resource);

    auto [needs_sched, fut] = actor_zeta::send(actor.get(), &test_actor::test);

    auto info = actor->resume(100);
    // Future is ready after resume() - no need to call get()

    // Should be able to switch on resume_info directly
    bool switched = false;
    switch (info) {
        case actor_zeta::scheduler::resume_result::resume:
            FAIL("Should not be resume");
            break;
        case actor_zeta::scheduler::resume_result::awaiting:
            switched = true;
            break;
        case actor_zeta::scheduler::resume_result::done:
            FAIL("Should not be done");
            break;
        case actor_zeta::scheduler::resume_result::shutdown:
            FAIL("Should not be shutdown");
            break;
    }

    REQUIRE(switched);
    REQUIRE(info.handled == 1);
}

TEST_CASE("resume_info - a step that moved a chain on is not an empty poll") {
    auto* resource = std::pmr::get_default_resource();
    auto actor = actor_zeta::spawn<gate_actor>(resource);
    actor_zeta::promise<void> first(resource);
    actor_zeta::promise<void> second(resource);
    actor->first_ = first.get_future();
    actor->second_ = second.get_future();

    auto [needs_sched, fut] = actor_zeta::send(actor.get(), &gate_actor::wait_two);
    REQUIRE(needs_sched);

    // The message is taken, the behavior suspends on the first gate.
    auto taken = actor->resume(100);
    REQUIRE(taken.result == actor_zeta::scheduler::resume_result::resume);
    REQUIRE(taken.handled == 1);

    // Nothing settled: a poll that moved nothing.
    auto idle = actor->resume(100);
    REQUIRE(idle.result == actor_zeta::scheduler::resume_result::resume);
    REQUIRE(idle.handled == 0);

    // The first gate settles: the step continues the chain, which suspends on the second gate.
    first.set_value();
    auto moved = actor->resume(100);
    REQUIRE(moved.result == actor_zeta::scheduler::resume_result::resume);
    REQUIRE(moved.handled >= 1);

    // The second gate settles: the chain ends, the actor parks.
    second.set_value();
    auto finished = actor->resume(100);
    REQUIRE(finished.result == actor_zeta::scheduler::resume_result::awaiting);
    REQUIRE(finished.handled >= 1);
    REQUIRE(fut.is_ready());
}

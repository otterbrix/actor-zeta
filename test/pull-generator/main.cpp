#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>

#include <memory_resource>

#include <actor-zeta.hpp>

using namespace actor_zeta;

namespace {

    class pull_wait_actor final : public basic_actor<pull_wait_actor> {
    public:
        explicit pull_wait_actor(std::pmr::memory_resource* res, unique_future<int> gate)
            : basic_actor<pull_wait_actor>(res)
            , gate_(std::move(gate)) {}

        unique_future<int> wait_and_add(int bonus) {
            int v = co_await std::move(gate_);
            co_return v + bonus;
        }

        unique_future<int> echo(int x) { co_return x; }

        using dispatch_traits = actor_zeta::dispatch_traits<&pull_wait_actor::wait_and_add, &pull_wait_actor::echo>;

        behavior_t behavior(mailbox::message* msg) {
            if (msg->command() == msg_id<pull_wait_actor, &pull_wait_actor::wait_and_add>) {
                co_await dispatch(this, &pull_wait_actor::wait_and_add, msg);
            } else if (msg->command() == msg_id<pull_wait_actor, &pull_wait_actor::echo>) {
                co_await dispatch(this, &pull_wait_actor::echo, msg);
            }
        }

    private:
        unique_future<int> gate_;
    };

} // namespace

TEST_CASE("suspended co_await keeps turn with handled==0 until settled, then parks") {
    auto* res = std::pmr::get_default_resource();
    promise<int> gate_promise(res);
    auto gate_future = gate_promise.get_future();

    auto actor = spawn<pull_wait_actor>(res, std::move(gate_future));
    auto [needs_sched, f] = send(actor.get(), &pull_wait_actor::wait_and_add, 5);
    REQUIRE(needs_sched);

    // Step 1: pops the message (handled == 1), suspends on co_await -> keeps the turn (resume).
    auto step1 = actor->resume(1);
    REQUIRE(step1.result == scheduler::resume_result::resume);
    REQUIRE(step1.handled == 1);
    REQUIRE(!f.is_ready());

    // Step 2: still suspended -> idle poll (handled == 0), keeps the turn (resume).
    auto step2 = actor->resume(1);
    REQUIRE(step2.result == scheduler::resume_result::resume);
    REQUIRE(step2.handled == 0);
    REQUIRE(!f.is_ready());

    // Settle the awaited future externally: no wakeup, actor is pulled on next step.
    gate_promise.set_value(37);

    // Step 3: continues chain (handled == 1), finishes behavior, parks (awaiting).
    auto step3 = actor->resume(1);
    REQUIRE(step3.result == scheduler::resume_result::awaiting);
    REQUIRE(step3.handled == 1);
    REQUIRE(f.is_ready());
    REQUIRE(!f.failed());
    REQUIRE(std::move(f).take_ready() == 42);

    // Close parked actor cleanly.
    auto closed = actor->close();
    REQUIRE(closed.is_ready());
}

TEST_CASE("continued chain counts against max_throughput budget") {
    auto* res = std::pmr::get_default_resource();
    promise<int> gate_promise(res);
    auto gate_future = gate_promise.get_future();

    auto actor = spawn<pull_wait_actor>(res, std::move(gate_future));
    auto [needs1, f1] = send(actor.get(), &pull_wait_actor::wait_and_add, 1);
    auto [needs2, f2] = send(actor.get(), &pull_wait_actor::echo, 99);
    REQUIRE(needs1);
    REQUIRE(!needs2);

    auto step1 = actor->resume(1);
    REQUIRE(step1.result == scheduler::resume_result::resume);
    REQUIRE(step1.handled == 1);

    gate_promise.set_value(10);

    // Budget is 1: continuing the settled chain uses the budget, so the second message stays queued.
    auto step2 = actor->resume(1);
    REQUIRE(step2.result == scheduler::resume_result::resume);
    REQUIRE(step2.handled == 1);
    REQUIRE(f1.is_ready());
    REQUIRE(!f1.failed());
    REQUIRE(std::move(f1).take_ready() == 11);
    REQUIRE(!f2.is_ready());

    auto step3 = actor->resume(1);
    REQUIRE(step3.result == scheduler::resume_result::awaiting);
    REQUIRE(step3.handled == 1);
    REQUIRE(f2.is_ready());
    REQUIRE(!f2.failed());
    REQUIRE(std::move(f2).take_ready() == 99);

    auto closed = actor->close();
    REQUIRE(closed.is_ready());
}

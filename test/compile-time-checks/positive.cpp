#include <actor-zeta.hpp>
#include <cassert>

struct good_actor final : actor_zeta::basic_actor<good_actor> {
    explicit good_actor(std::pmr::memory_resource* res)
        : actor_zeta::basic_actor<good_actor>(res) {}
    actor_zeta::unique_future<int> add(int a, int b) { co_return a + b; }
    using dispatch_traits = actor_zeta::dispatch_traits<&good_actor::add>;
    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message* msg) {
        if (msg->command() == actor_zeta::msg_id<good_actor, &good_actor::add>) {
            co_await actor_zeta::dispatch(this, &good_actor::add, msg);
        }
        co_return;
    }
};

static_assert(actor_zeta::detail::is_actor<good_actor>);
static_assert(sizeof(actor_zeta::scheduler::job_ptr) == 2 * sizeof(void*));
static_assert(std::is_nothrow_move_constructible_v<actor_zeta::mailbox::message>);
static_assert(std::is_nothrow_move_constructible_v<actor_zeta::detail::rtt>);
static_assert(std::is_empty_v<actor_zeta::detail::result_storage<void>>);
static_assert(sizeof(actor_zeta::detail::shared_state<void>) == sizeof(actor_zeta::detail::shared_state<char>));

int main() {
    auto* res = std::pmr::get_default_resource();
    auto a = actor_zeta::spawn<good_actor>(res);
    auto [needs_sched, fut] = actor_zeta::send(a.get(), &good_actor::add, 2, 3);
    assert(needs_sched);
    auto close_f = a->close();
    while (!fut.is_ready() || !close_f.is_ready()) {
        (void)a->resume(16);
    }
    assert(!fut.failed());
    assert(std::move(fut).take_ready() == 5);
    assert(!close_f.failed());
    std::move(close_f).take_ready();
    return 0;
}

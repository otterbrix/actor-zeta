#include <actor-zeta.hpp>

struct actor_a final : actor_zeta::basic_actor<actor_a> {
    explicit actor_a(std::pmr::memory_resource* res)
        : actor_zeta::basic_actor<actor_a>(res) {}
    actor_zeta::unique_future<void> ping() { co_return; }
    using dispatch_traits = actor_zeta::dispatch_traits<&actor_a::ping>;
    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message*) { co_return; }
};

struct actor_b final : actor_zeta::basic_actor<actor_b> {
    explicit actor_b(std::pmr::memory_resource* res)
        : actor_zeta::basic_actor<actor_b>(res) {}
    actor_zeta::unique_future<void> pong() { co_return; }
    using dispatch_traits = actor_zeta::dispatch_traits<&actor_b::pong>;
    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message*) { co_return; }
};

int main() {
    auto* res = std::pmr::get_default_resource();
    auto b = actor_zeta::spawn<actor_b>(res);
    auto r = actor_zeta::send(b.get(), &actor_a::ping);
    (void)r;
}

#include <actor-zeta.hpp>

struct dup_actor final : actor_zeta::basic_actor<dup_actor> {
    explicit dup_actor(std::pmr::memory_resource* res)
        : actor_zeta::basic_actor<dup_actor>(res) {}
    actor_zeta::unique_future<void> ping() { co_return; }
    using dispatch_traits = actor_zeta::dispatch_traits<&dup_actor::ping, &dup_actor::ping>;
    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message*) { co_return; }
};

int main() {}

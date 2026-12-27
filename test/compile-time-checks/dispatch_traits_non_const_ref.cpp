#include <actor-zeta.hpp>

struct ref_actor final : actor_zeta::basic_actor<ref_actor> {
    explicit ref_actor(std::pmr::memory_resource* res)
        : actor_zeta::basic_actor<ref_actor>(res) {}
    actor_zeta::unique_future<void> bad(int&) { co_return; }
    using dispatch_traits = actor_zeta::dispatch_traits<&ref_actor::bad>;
    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message*) { co_return; }
};

int main() {}

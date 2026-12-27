#include <actor-zeta.hpp>
#include <string>

struct bad_actor final : actor_zeta::basic_actor<bad_actor> {
    explicit bad_actor(std::pmr::memory_resource* res)
        : actor_zeta::basic_actor<bad_actor>(res) {}
    actor_zeta::unique_future<void> bad(const std::string&) { co_return; }
    using dispatch_traits = actor_zeta::dispatch_traits<>;
    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message* msg) {
        co_await actor_zeta::dispatch(this, &bad_actor::bad, msg);
    }
};

int main() {}

#pragma once

#include <actor-zeta.hpp>
#include <actor-zeta/scheduler/scheduler.hpp>
#include <actor-zeta/scheduler/sharing_scheduler.hpp>
#include <map>

template<typename Actor>
class simple_supervisor final : public actor_zeta::actor::actor_mixin<simple_supervisor<Actor>> {
    std::unique_ptr<Actor, actor_zeta::pmr::deleter_t> actor_0_;
    std::unique_ptr<Actor, actor_zeta::pmr::deleter_t> actor_1_;
    actor_zeta::scheduler::sharing_scheduler* scheduler_;
    std::pmr::memory_resource* resource_;

public:
    template<typename T>
    using unique_future = actor_zeta::unique_future<T>;

    explicit simple_supervisor(std::pmr::memory_resource* ptr, actor_zeta::scheduler::sharing_scheduler* sched = nullptr)
        : actor_zeta::actor::actor_mixin<simple_supervisor<Actor>>()
        , actor_0_(nullptr, actor_zeta::pmr::deleter_t(ptr))
        , actor_1_(nullptr, actor_zeta::pmr::deleter_t(ptr))
        , scheduler_(sched)
        , resource_(ptr) {
    }

    std::pmr::memory_resource* resource() const noexcept {
        return resource_;
    }

    void set_scheduler(actor_zeta::scheduler::sharing_scheduler* sched) {
        scheduler_ = sched;
    }

    actor_zeta::unique_future<void> prepare() {
        actor_0_ = actor_zeta::spawn<Actor>(resource_);
        actor_1_ = actor_zeta::spawn<Actor>(resource_);
        actor_0_->set_partner(actor_1_.get());
        actor_1_->set_partner(actor_0_.get());
        co_return;
    }

private:
    // This supervisor is the run queue: singlethreaded's ping_pong_actor holds no
    // scheduler and cannot enqueue its partner, so nothing else will ever run the
    // children. A `resume` verdict means "put me back in a run queue" -- discharge it here.
    static void drive(Actor* child) {
        while (child->resume(1).result == actor_zeta::scheduler::resume_result::resume) {
        }
    }

public:
    actor_zeta::unique_future<void> send() {
        if (actor_0_ && scheduler_) {
            auto [needs_sched, future] = actor_zeta::send(actor_0_.get(), &Actor::start);
            actor_zeta::detail::ignore_unused(future);
            if (needs_sched) {
                scheduler_->enqueue(actor_0_.get());
            }
        } else if (actor_0_) {
            auto [needs_sched, future] = actor_zeta::send(actor_0_.get(), &Actor::start);
            actor_zeta::detail::ignore_unused(future);
            // One message each: start -> ping -> pong, so three passes over the pair. A child
            // runs only on a turn: the one send() handed out, or the one its partner recorded.
            if (needs_sched) {
                drive(actor_0_.get());
            }
            if (actor_0_->take_partner_obligation()) {
                drive(actor_1_.get());
            }
            if (actor_1_->take_partner_obligation()) {
                drive(actor_0_.get());
            }
        }
        co_return;
    }

    actor_zeta::behavior_t behavior(actor_zeta::mailbox::message* msg) {

        auto cmd = msg->command();
        if (cmd == actor_zeta::msg_id<simple_supervisor, &simple_supervisor::prepare>) {
            co_await actor_zeta::dispatch(this, &simple_supervisor::prepare, msg);
        } else if (cmd == actor_zeta::msg_id<simple_supervisor, &simple_supervisor::send>) {
            co_await actor_zeta::dispatch(this, &simple_supervisor::send, msg);
        }


    }

    using dispatch_traits = actor_zeta::dispatch_traits<
        &simple_supervisor::prepare,
        &simple_supervisor::send
    >;

    std::pair<bool, actor_zeta::detail::enqueue_result> enqueue_impl(actor_zeta::mailbox::message_ptr msg) {
        (void)behavior(msg.get());
        return {false, actor_zeta::detail::enqueue_result::success};
    }

protected:
};
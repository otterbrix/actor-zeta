#pragma once

#include <bit>
#include <memory_resource>
#include <type_traits>

#include <actor-zeta/actor/forwards.hpp>
#include <actor-zeta/detail/forwards.hpp>
#include <actor-zeta/detail/queue/singly_linked.hpp>
#include <actor-zeta/detail/rtt.hpp>
#include <actor-zeta/mailbox/forwards.hpp>
#include <actor-zeta/mailbox/id.hpp>

namespace actor_zeta::detail {
    template<typename T> struct shared_state;
}

namespace actor_zeta {
    template<typename T> class promise;
}

namespace actor_zeta { namespace mailbox {

    class message final : public actor_zeta::detail::singly_linked<message> {
    public:
        // A message lives inside a PMR block behind a BlockHdr, so `delete p` would
        // hand the global allocator a pointer that is not the allocation base.
        // Declaring this makes the queues refuse std::default_delete at compile time.
        using deleter_type = message_deleter;

        message() = delete;
        message(const message&) = delete;
        message& operator=(const message&) = delete;
        message(message&& other) noexcept;
        message& operator=(message&& other) noexcept;

        explicit message(std::pmr::memory_resource* /* resource */);
        message(std::pmr::memory_resource* /* resource */, message_id /*name*/);
        message(std::pmr::memory_resource* /* resource */, message_id /*name*/, actor_zeta::detail::rtt&& /*body*/);

        message(std::allocator_arg_t, std::pmr::memory_resource* resource, message&& other) noexcept;

        ~message() noexcept;
        auto command() const noexcept -> message_id;

        // Restamp the command for router/delegation patterns; body and result_slot
        // travel with the message untouched.
        void set_command(message_id id) noexcept { command_ = id; }

        auto body() -> actor_zeta::detail::rtt&;
        auto body_uninitialized() noexcept -> actor_zeta::detail::rtt& { return body_; }
        void swap(message& other) noexcept;
        bool is_high_priority() const;

        // Type-erased result slot: shared_state<T>* for unique_future.
        // cleanup_fn_ runs in ~message() unless transfer_ownership() was called.

        template<typename T>
        void init_future_slot(::actor_zeta::detail::shared_state<T>* state) noexcept {
            result_slot_ = state;
            cleanup_fn_ = [](void* p) {
                auto* s = static_cast<::actor_zeta::detail::shared_state<T>*>(p);
                s->set_error(std::make_error_code(std::errc::operation_canceled));
                [[maybe_unused]] bool deallocated = s->release_promise();
            };
        }

        // close()'s marker. However it dies -- processed, cancelled by an earlier close(), refused
        // by a closed mailbox, bounced by delete -- the actor takes no more messages, and that is
        // all its future reports: every path settles it with a value.
        // A template like init_future_slot: shared_state is only declared here.
        template<typename T>
        void init_close_slot(::actor_zeta::detail::shared_state<T>* state) noexcept {
            static_assert(std::is_void_v<T>, "close()'s marker carries no value");
            result_slot_ = state;
            cleanup_fn_ = [](void* p) {
                auto* s = static_cast<::actor_zeta::detail::shared_state<T>*>(p);
                s->set_value();
                [[maybe_unused]] bool deallocated = s->release_promise();
            };
        }

        // Non-owning promise view onto the slot (for dispatch).
        template<typename T>
        [[nodiscard]] actor_zeta::promise<T> get_result_promise() const noexcept;

        // After this call ~message() will NOT run cleanup_fn_ (the dispatch coroutine owns it).
        void transfer_ownership() noexcept {
            cleanup_fn_ = nullptr;
        }

        [[nodiscard]] bool has_result_slot() const noexcept {
            return result_slot_ != nullptr;
        }

    private:
        message_id command_;
        actor_zeta::detail::rtt body_;

        void* result_slot_ = nullptr;
        void (*cleanup_fn_)(void*) = nullptr;
    };

    static_assert(std::is_move_constructible_v<message>);
    static_assert(std::is_nothrow_move_constructible_v<message>);
    static_assert(std::is_nothrow_move_assignable_v<message>);
    static_assert(!std::is_copy_constructible_v<message>);

    namespace detail {

        constexpr std::size_t align_up(std::size_t n, std::size_t a) {
            return (n + (a - 1)) & ~(a - 1);
        }

        constexpr std::size_t kAllocAlign =
            alignof(std::max_align_t) < alignof(message)
                ? alignof(message)
                : alignof(std::max_align_t);

        struct BlockHdr {
            std::pmr::memory_resource* r;
            std::size_t total;
            std::size_t align;
        };

        constexpr std::size_t kFront = align_up(sizeof(BlockHdr), alignof(message));

        static_assert(std::is_standard_layout_v<BlockHdr>, "BlockHdr must be standard-layout");
        static_assert(std::is_trivially_copyable_v<BlockHdr>, "BlockHdr must be trivially copyable");
        static_assert(std::has_single_bit(kAllocAlign), "kAllocAlign must be a power of two");
        static_assert(kFront >= sizeof(BlockHdr), "kFront must cover BlockHdr");
        static_assert(kFront % alignof(message) == 0, "kFront must align message");

        inline BlockHdr* hdr_from_message(void* pmsg) {
            unsigned char* base = static_cast<unsigned char*>(pmsg) - kFront;
            return reinterpret_cast<BlockHdr*>(base);
        }

        inline void* base_from_message(void* pmsg) {
            return static_cast<unsigned char*>(pmsg) - kFront;
        }

    } // namespace detail

    // message_deleter::operator() — declared in forwards.hpp.
    inline void message_deleter::operator()(message* p) const noexcept {
        if (!p)
            return;
        detail::BlockHdr* hdr = detail::hdr_from_message(p);
        p->~message();
        hdr->r->deallocate(detail::base_from_message(p), hdr->total, hdr->align);
    }

    static_assert(std::is_empty_v<message_deleter>, "EBO expected");

    template<class... Args>
    message_ptr pmr_make_message(std::pmr::memory_resource* resource, Args&&... args) {
        constexpr std::size_t front = detail::kFront;
        constexpr std::size_t msg_size = sizeof(message);
        const std::size_t total = front + msg_size;

        void* raw = resource->allocate(total, detail::kAllocAlign);
        unsigned char* base = static_cast<unsigned char*>(raw);

        detail::BlockHdr* hdr = reinterpret_cast<detail::BlockHdr*>(base);
        hdr->r = resource;
        hdr->total = total;
        hdr->align = detail::kAllocAlign;

        void* msg_place = base + front;
        message* msg = nullptr;
#ifdef __cpp_exceptions
        try {
            msg = new (msg_place) message(std::forward<Args>(args)...);
        } catch (...) {
            resource->deallocate(raw, total, detail::kAllocAlign);
            throw;
        }
#else
        msg = new (msg_place) message(std::forward<Args>(args)...);
#endif

        return message_ptr(msg, message_deleter{});
    }

    // Allocates BlockHdr + message + rtt payload in one single PMR block (no separate rtt alloc).
    template<class... Args>
    message_ptr pmr_make_message_with_body(std::pmr::memory_resource* resource, message_id cmd, Args&&... args) {
        constexpr std::size_t body_al = actor_zeta::detail::rtt::body_align<Args...>();
        constexpr std::size_t block_align = detail::kAllocAlign < body_al ? body_al : detail::kAllocAlign;
        constexpr std::size_t front = detail::kFront;
        constexpr std::size_t body_off = detail::align_up(front + sizeof(message), body_al);
        constexpr std::size_t total = body_off + actor_zeta::detail::rtt::body_size<Args...>();

        static_assert(std::has_single_bit(block_align), "block_align must be a power of two");
        static_assert(body_off >= front + sizeof(message), "body_off must not overlap message");
        static_assert(body_off % body_al == 0, "body_off must preserve body alignment");

        void* raw = resource->allocate(total, block_align);
        unsigned char* base = static_cast<unsigned char*>(raw);

        detail::BlockHdr* hdr = reinterpret_cast<detail::BlockHdr*>(base);
        hdr->r = resource;
        hdr->total = total;
        hdr->align = block_align;

        void* msg_place = base + front;
        message* msg = new (msg_place) message(resource, cmd);
#ifdef __cpp_exceptions
        try {
            msg->body_uninitialized().construct_in_place(base + body_off, std::forward<Args>(args)...);
        } catch (...) {
            msg->~message();
            resource->deallocate(raw, total, block_align);
            throw;
        }
#else
        msg->body_uninitialized().construct_in_place(base + body_off, std::forward<Args>(args)...);
#endif

        return message_ptr(msg, message_deleter{});
    }

}} // namespace actor_zeta::mailbox

inline void swap(actor_zeta::mailbox::message& lhs, actor_zeta::mailbox::message& rhs) noexcept {
    lhs.swap(rhs);
}

// promise<T> full definition is needed below to instantiate get_result_promise.
#include <actor-zeta/detail/future.hpp>

namespace actor_zeta { namespace mailbox {

template<typename T>
actor_zeta::promise<T> message::get_result_promise() const noexcept {
    auto* state = static_cast<::actor_zeta::detail::shared_state<T>*>(result_slot_);
    return actor_zeta::promise<T>(state);
}

}} // namespace actor_zeta::mailbox

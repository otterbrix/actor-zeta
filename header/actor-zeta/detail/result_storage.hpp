#pragma once

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory_resource>
#include <type_traits>
#include <utility>

namespace actor_zeta { namespace detail {

    // Asking a valueless storage for its value has no correct answer: T take() cannot
    // return "nothing", and the union member was never made active, so reading it is
    // undefined behaviour -- silently, in Release. Refuse instead, unconditionally and
    // in every build. An assert would not do: it is exactly NDEBUG that turns this into
    // UB, and NDEBUG is what ships.
    [[noreturn]] inline void refuse_valueless_extraction(const char* where) noexcept {
        std::fprintf(stderr,
                     "actor-zeta: %s on a future that holds no value.\n"
                     "  A promise can be released without ever producing one (a send() to a\n"
                     "  closing mailbox cancels it), and is_ready() reports the released bit,\n"
                     "  not the presence of a value. Gate on failed() before extracting.\n",
                     where);
        std::abort();
    }

    template<typename T>
    inline constexpr bool is_trivially_move_constructible_and_destructible_v =
        std::is_trivially_move_constructible_v<T> &&
        std::is_trivially_destructible_v<T>;

    // Outcome presence is tracked by shared_state::flags_ (value_set && !consumed),
    // saving 8 bytes on every 8-byte-aligned shared_state<T>.
    template<typename T>
    struct result_storage {
        union storage_t {
            char dummy_;
            T value_;
            storage_t() noexcept
                : dummy_() {}
            ~storage_t() {}
        } storage_;

        result_storage() noexcept = default;
        explicit result_storage(std::pmr::memory_resource*) noexcept
            : storage_() {}

        ~result_storage() noexcept = default;

        result_storage(const result_storage&) = delete;
        result_storage& operator=(const result_storage&) = delete;
        result_storage(result_storage&&) = delete;
        result_storage& operator=(result_storage&&) = delete;

        template<typename... Args>
        void emplace(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
            new (&storage_.value_) T(std::forward<Args>(args)...);
        }

        void destroy() noexcept {
            if constexpr (!std::is_trivially_destructible_v<T>) {
                storage_.value_.~T();
            }
        }

        [[nodiscard]] T take() noexcept(std::is_nothrow_move_constructible_v<T>) {
            if constexpr (is_trivially_move_constructible_and_destructible_v<T>) {
                return storage_.value_;
            } else {
                T result = std::move(storage_.value_);
                storage_.value_.~T();
                return result;
            }
        }

        [[nodiscard]] T& get() noexcept {
            return storage_.value_;
        }

        [[nodiscard]] const T& get() const noexcept {
            return storage_.value_;
        }
    };

    // Nothing to store, but the same shape as result_storage<T>: shared_state<T> is
    // one template for every T, and without these it would need a second copy of
    // itself just to avoid naming take()/get() on void.
    template<>
    struct result_storage<void> {
        explicit result_storage(std::pmr::memory_resource*) noexcept {}

        result_storage() noexcept = default;
        result_storage(const result_storage&) = default;
        result_storage(result_storage&&) noexcept = default;
        result_storage& operator=(const result_storage&) = default;
        result_storage& operator=(result_storage&&) noexcept = default;

        void emplace() noexcept {}

        // `return <void expression>;` in a void function is legal, which is what lets
        // shared_state::take_value() stay a single body.
        void take() noexcept {}
        void get() noexcept {}
        void get() const noexcept {}
    };

    // shared_state<void> holds one of these by value; an empty member lands in the
    // padding after flags_, a non-empty one grows every void future's allocation.
    static_assert(std::is_empty_v<result_storage<void>>,
                  "result_storage<void> must stay empty");

}} // namespace actor_zeta::detail
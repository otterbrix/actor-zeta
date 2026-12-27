#pragma once

#include <actor-zeta/actor/dispatch_traits.hpp>
#include <actor-zeta/mailbox/make_message.hpp>

namespace actor_zeta {

    namespace detail {

        template<typename Actor, auto MethodPtr, typename... Args>
        struct validate_send_args {
            using callable_trait = type_traits::callable_trait<decltype(MethodPtr)>;
            using method_result_type = typename callable_trait::result_type;
            using expected_args = typename callable_trait::args_types;
            using provided_args = type_traits::type_list<Args...>;

            static constexpr size_t expected_count = callable_trait::number_of_arguments;
            static constexpr size_t provided_count = sizeof...(Args);

            static_assert(
                expected_count == provided_count,
                "send(): argument count mismatch - check method signature");

            static_assert(
                args_compatible_v<expected_args, provided_args>,
                "send(): argument types are not compatible with method signature");

            static_assert(
                all_args_storable_v<Args...>,
                "send(): all arguments must be storable in message "
                "(move/copy constructible, not abstract)");
        };

        template<typename Actor, auto MethodPtr, uint64_t ActionId, typename ActorPtr, typename... Args>
        inline auto dispatch_method_impl(ActorPtr* actor, Args&&... args)
            -> send_result_t<Actor, typename type_traits::callable_trait<decltype(MethodPtr)>::result_type> {
            // Instantiated for its static_asserts only.
            [[maybe_unused]] const validate_send_args<Actor, MethodPtr, Args...> arg_check{};

            using callable_trait = type_traits::callable_trait<decltype(MethodPtr)>;
            using method_result_type = typename callable_trait::result_type;

            auto cmd = mailbox::make_message_id(ActionId);

            // dispatch_traits rejects any other return type before we get here.
            using value_type = typename type_traits::is_unique_future<method_result_type>::value_type;

            auto [msg, future] = detail::make_message<value_type>(
                actor->resource(), cmd, std::forward<Args>(args)...);
#ifndef NDEBUG
            // The actor that answers (see shared_state::target_); always store the most-derived
            // pointer so it matches static_cast<const void*>(self()) even with multiple inheritance.
            if constexpr (std::is_base_of_v<ActorPtr, Actor>) {
                future.internal_state()->target_ = static_cast<const Actor*>(actor);
            } else if constexpr (std::is_base_of_v<Actor, ActorPtr>) {
                future.internal_state()->target_ = static_cast<const ActorPtr*>(actor);
            }
#endif

            // On queue_closed the message destructor calls cleanup_fn_, which sets
            // operation_canceled on the slot and releases the promise — no manual
            // handling needed here.
            auto [needs_sched, result] = actor->enqueue_impl(std::move(msg));
            ignore_unused(result);
            return {needs_sched, std::move(future)};
        }

        template<typename Interface, auto MethodPtr, uint64_t ActionId, typename... Args>
        inline auto dispatch_method_impl_address(actor::address_t target, Args&&... args)
            -> send_result_t<Interface, typename type_traits::callable_trait<decltype(MethodPtr)>::result_type> {
            // Instantiated for its static_asserts only.
            [[maybe_unused]] const validate_send_args<Interface, MethodPtr, Args...> arg_check{};

            using callable_trait = type_traits::callable_trait<decltype(MethodPtr)>;
            using method_result_type = typename callable_trait::result_type;

            auto cmd = mailbox::make_message_id(ActionId);

            using value_type = typename type_traits::is_unique_future<method_result_type>::value_type;

            auto [msg, future] = detail::make_message<value_type>(
                target.resource(), cmd, std::forward<Args>(args)...);
#ifndef NDEBUG
            future.internal_state()->target_ = target.get(); // see shared_state::target_
#endif
            auto [needs_sched, result] = target.enqueue_impl(std::move(msg));
            ignore_unused(result);
            return {needs_sched, std::move(future)};
        }

    } // namespace detail

    // send() for Actor* (direct actor pointer)

    template<typename ActorPtr, typename Method, typename... Args,
             typename Actor = typename type_traits::callable_trait<Method>::class_type>
    [[nodiscard]] inline auto send(ActorPtr* actor, Method method, Args&&... args)
        -> detail::send_result_t<Actor, typename type_traits::callable_trait<Method>::result_type> {
        using result_type = typename type_traits::callable_trait<Method>::result_type;

        static_assert(
            std::is_base_of_v<Actor, std::remove_cv_t<ActorPtr>> ||
                std::is_base_of_v<std::remove_cv_t<ActorPtr>, Actor>,
            "send(): ActorPtr is unrelated to the method's Actor class");

        static_assert(detail::validate_method_for_send<Actor, Method>::valid,
                      "send(): Method validation failed - see above for details");

        static_assert(!std::is_same_v<result_type, bool>,
                      "Actor methods must not return bool. "
                      "Use void or other types - all return results via promise/future.");

        assert(actor != nullptr && "target actor must not be null");

        using methods = typename Actor::dispatch_traits::methods;

        return runtime_dispatch_helper<Actor, Method, methods>::dispatch(
            method, actor, std::forward<Args>(args)...);
    }

    // send() for address_t (interface polymorphism)

    template<typename Method, typename... Args,
             typename Interface = typename type_traits::callable_trait<Method>::class_type>
        requires detail::is_interface<Interface>
    [[nodiscard]] inline auto send(actor::address_t target, Method method, Args&&... args)
        -> detail::send_result_t<Interface, typename type_traits::callable_trait<Method>::result_type> {
        using result_type = typename type_traits::callable_trait<Method>::result_type;

        static_assert(detail::validate_method_for_send<Interface, Method>::valid,
                      "send(): Method validation failed - see above for details");

        static_assert(!std::is_same_v<result_type, bool>,
                      "Actor methods must not return bool. "
                      "Use void or other types - all return results via promise/future.");

        assert(target && "target address must not be empty");

        using methods = typename Interface::dispatch_traits::methods;

        return runtime_dispatch_helper_address<Interface, Method, methods>::dispatch(
            method, target, std::forward<Args>(args)...);
    }

    // send() for address_t when Method belongs to Actor (not Interface).
    template<typename Method, typename... Args,
             typename Actor = typename type_traits::callable_trait<Method>::class_type>
        requires detail::is_actor<Actor>
    [[nodiscard]] inline auto send(actor::address_t target, Method method, Args&&... args)
        -> detail::send_result_t<Actor, typename type_traits::callable_trait<Method>::result_type> {
        using result_type = typename type_traits::callable_trait<Method>::result_type;

        static_assert(detail::validate_method_for_send<Actor, Method>::valid,
                      "send(): Method validation failed - see above for details");

        static_assert(!std::is_same_v<result_type, bool>,
                      "Actor methods must not return bool. "
                      "Use void or other types - all return results via promise/future.");

        assert(target && "target address must not be empty");

        auto* actor = static_cast<Actor*>(target.get());
        using methods = typename Actor::dispatch_traits::methods;

        return runtime_dispatch_helper<Actor, Method, methods>::dispatch(
            method, actor, std::forward<Args>(args)...);
    }

} // namespace actor_zeta

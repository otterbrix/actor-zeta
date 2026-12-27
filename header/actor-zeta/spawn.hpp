#pragma once
#include <memory>
#include <actor-zeta/detail/memory.hpp>
#include <memory_resource>

namespace actor_zeta {

    template<
        class Target,
        class... Args>
    [[nodiscard]] std::unique_ptr<Target, actor_zeta::pmr::deleter_t> spawn(std::pmr::memory_resource* resource, Args&&... args) {
        using type = typename std::decay<Target>::type;
        static_assert(!std::is_abstract_v<type>,
                      "spawn(): cannot instantiate an abstract actor type");
        static_assert(std::is_constructible_v<type, std::pmr::memory_resource*, Args&&...>,
                      "spawn(): target type must be constructible with (std::pmr::memory_resource*, Args...)");
        auto* target_ptr = actor_zeta::pmr::allocate_ptr<type>(resource, resource, std::forward<Args&&>(args)...);
        return {target_ptr, actor_zeta::pmr::deleter_t{resource}};
    }

    template<class Target>
    [[nodiscard]] std::unique_ptr<Target, actor_zeta::pmr::deleter_t> spawn(std::pmr::memory_resource* resource) {
        using type = typename std::decay<Target>::type;
        static_assert(!std::is_abstract_v<type>,
                      "spawn(): cannot instantiate an abstract actor type");
        static_assert(std::is_constructible_v<type, std::pmr::memory_resource*>,
                      "spawn(): target type must be constructible with (std::pmr::memory_resource*)");
        auto* target_ptr = actor_zeta::pmr::allocate_ptr<type>(resource, resource);
        return {target_ptr, actor_zeta::pmr::deleter_t{resource}};
    }

} // namespace actor_zeta
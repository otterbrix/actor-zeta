#pragma once

#include <cassert>
#include <concepts>

#include <memory_resource>

namespace actor_zeta { namespace pmr {

    template<typename T>
    concept has_placement = requires {
        { T::placement };
    };

    template<class Target, class... Args>
        requires has_placement<Target>
    [[nodiscard]] Target* allocate_ptr(std::pmr::memory_resource* resource, Args&&... args) {
        assert(resource);
        auto* buffer = resource->allocate(sizeof(Target), alignof(Target));
#ifdef __cpp_exceptions
        try {
            return new (buffer, Target::placement) Target(std::forward<Args>(args)...);
        } catch (...) {
            resource->deallocate(buffer, sizeof(Target), alignof(Target));
            throw;
        }
#else
        return new (buffer, Target::placement) Target(std::forward<Args>(args)...);
#endif
    }

    template<class Target, class... Args>
        requires(!has_placement<Target>)
    [[nodiscard]] Target* allocate_ptr(std::pmr::memory_resource* resource, Args&&... args) {
        assert(resource);
        auto* buffer = resource->allocate(sizeof(Target), alignof(Target));
#ifdef __cpp_exceptions
        try {
            return new (buffer) Target(std::forward<Args>(args)...);
        } catch (...) {
            resource->deallocate(buffer, sizeof(Target), alignof(Target));
            throw;
        }
#else
        return new (buffer) Target(std::forward<Args>(args)...);
#endif
    }

    template<class Target>
    void deallocate_ptr(std::pmr::memory_resource* resource, Target* target) {
        assert(resource);
        assert(target);
        if constexpr (requires { typename Target::is_cooperative_actor_type; }) {
            // An actor frees itself (cooperative_actor's destroying delete): the right destructor
            // and sizeof(Actor) even through a base pointer, into the resource the actor holds.
            assert(target->resource() == resource && "actor freed into a resource it was not spawned from");
            delete target;
        } else {
            target->~Target();
            resource->deallocate(target, sizeof(Target), alignof(Target));
        }
    }

    class deleter_t final {
    public:
        explicit deleter_t(std::pmr::memory_resource* resource)
            : resource_([](std::pmr::memory_resource* res) {
                assert(res);
                return res;
            }(resource)) {}

        template<typename Target>
        void operator()(Target* target) {
            assert(target);
            assert(resource_);
            deallocate_ptr(resource_, target);
        }

    private:
        std::pmr::memory_resource* resource_;
    };
}} // namespace actor_zeta::pmr
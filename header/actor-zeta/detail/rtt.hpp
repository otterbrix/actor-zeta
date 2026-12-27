#pragma once

#include <memory_resource>
#include <actor-zeta/detail/type_list.hpp>
#include <actor-zeta/detail/type_traits.hpp>

#include <cassert>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <type_traits>
#include <utility>

namespace actor_zeta { namespace detail {

#ifdef __ENABLE_TESTS_MEASUREMENTS__

    namespace rtt_test {

        static size_t default_ctor_ = 0;
        static size_t move_ctor_ = 0;
        static size_t templated_ctor_ = 0;
        static size_t dtor_ = 0;

        static size_t move_operator_ = 0;

        inline void clear() {
            default_ctor_ = 0;
            move_ctor_ = 0;
            templated_ctor_ = 0;
            dtor_ = 0;
            move_operator_ = 0;
        }

    } // namespace rtt_test

#endif

    constexpr std::size_t align_up(std::size_t n, std::size_t align) noexcept {
        return (n + align - 1) & ~(align - 1);
    }

    inline std::pmr::memory_resource* check_resource(std::pmr::memory_resource* r) noexcept {
        assert(r && "memory_resource must not be nullptr");
        return r;
    }

    template<std::size_t N>
    constexpr std::size_t getSize() {
        return N;
    }

    template<std::size_t N, class Head, class... Args>
    constexpr std::size_t getSize() {
        return getSize<align_up(N, alignof(Head)) + sizeof(Head), Args...>();
    }

    template<class... Args>
    constexpr std::size_t getMaxAlign() noexcept {
        std::size_t max_align = alignof(std::max_align_t);
        ((max_align = alignof(Args) > max_align ? alignof(Args) : max_align), ...);
        return max_align;
    }

    template<typename T>
    void destroy(void* object) noexcept {
        static_cast<T*>(object)->~T();
    }

    class rtt final {
        using destroyer_t = void (*)(void*);

        struct objects_t {
            std::size_t offset;
            destroyer_t destroyer;
        };

        static_assert(std::is_trivially_copyable_v<objects_t>,
                      "rtt::objects_t must be trivially copyable");
        static_assert(std::is_standard_layout_v<objects_t>,
                      "rtt::objects_t must be standard-layout");

        std::pmr::memory_resource* memory_resource_ = nullptr;

        std::size_t alloc_size_ = 0;
        std::size_t alloc_align_ = alignof(std::max_align_t);

        char* data_ = nullptr;

        objects_t* objects_ = nullptr;
        std::size_t objects_idx_ = 0;

        void clear() noexcept {
            // Destroy in reverse order (LIFO)
            for (std::size_t i = objects_idx_; i-- > 0; ) {
                objects_[i].destroyer(data_ + objects_[i].offset);
            }

            if (data_ && memory_resource_) {
                memory_resource_->deallocate(data_, alloc_size_, alloc_align_);
            }
        }

        void reset_fields() noexcept {
            objects_idx_ = 0;
            alloc_size_ = 0;
            alloc_align_ = alignof(std::max_align_t);
            data_ = nullptr;
            objects_ = nullptr;
        }

        template<typename T>
        void push_back_no_realloc(T&& object, std::size_t& volume, std::size_t capacity) {
            using raw_type = actor_zeta::type_traits::decay_t<T>;
            auto space_left = capacity - volume;
            void* creation_place = data_ + volume;
            auto* aligned_place = static_cast<char*>(std::align(alignof(raw_type), sizeof(raw_type), creation_place, space_left));
            assert(aligned_place && "push_back_no_realloc: insufficient capacity");
            if (!aligned_place) {
                std::abort();
            }
            new (aligned_place) raw_type(std::forward<T>(object));
            const auto new_offset = static_cast<std::size_t>(aligned_place - data_);
            objects_[objects_idx_++] = objects_t{new_offset, &destroy<raw_type>};
            volume = new_offset + sizeof(raw_type);
        }

        std::size_t offset(std::size_t index) const {
            assert(index < objects_idx_ && "rtt::offset(): index out of bounds");
            return objects_[index].offset;
        }

        template<typename T>
        const T& get_by_offset(std::size_t offset) const {
            return *static_cast<const T*>(static_cast<const void*>(data_ + offset));
        }

        template<typename T>
        T& get_by_offset(std::size_t offset) {
            return *static_cast<T*>(static_cast<void*>(data_ + offset));
        }

    public:
        template<typename... Args>
        explicit rtt(std::pmr::memory_resource* resource, Args&&... args)
            : memory_resource_(check_resource(resource))
            , data_(nullptr)
            , objects_(nullptr)
            , objects_idx_(0) {

            if constexpr (sizeof...(Args) == 0) {
#ifdef __ENABLE_TESTS_MEASUREMENTS__
                rtt_test::templated_ctor_++;
#endif
                return;
            }

            constexpr std::size_t sz = getSize<0, actor_zeta::type_traits::decay_t<Args>...>();
            constexpr std::size_t max_align = getMaxAlign<objects_t, actor_zeta::type_traits::decay_t<Args>...>();
            constexpr std::size_t aligned_capacity = align_up(sz, alignof(objects_t));
            constexpr std::size_t total_size = aligned_capacity + sizeof...(Args) * sizeof(objects_t);

            alloc_size_ = total_size;
            alloc_align_ = max_align;
            data_ = static_cast<char*>(memory_resource_->allocate(total_size, max_align));
            assert(data_);
            objects_ = static_cast<objects_t*>(static_cast<void*>(data_ + aligned_capacity));
            assert(objects_);

            std::size_t volume = 0;
#ifdef __cpp_exceptions
            try {
                (push_back_no_realloc(std::forward<Args>(args), volume, sz), ...);
            } catch (...) {
                clear();
                throw;
            }
#else
            (push_back_no_realloc(std::forward<Args>(args), volume, sz), ...);
#endif

#ifdef __ENABLE_TESTS_MEASUREMENTS__
            rtt_test::templated_ctor_++;
#endif
        }

        rtt(std::pmr::memory_resource* resource)
            : memory_resource_(check_resource(resource))
            , data_(nullptr)
            , objects_(nullptr)
            , objects_idx_(0) {
#ifdef __ENABLE_TESTS_MEASUREMENTS__
            rtt_test::default_ctor_++;
#endif
        }

        rtt() = delete;

        rtt(rtt&& other) noexcept
            : memory_resource_(other.memory_resource_)
            , alloc_size_(other.alloc_size_)
            , alloc_align_(other.alloc_align_)
            , data_(other.data_)
            , objects_(other.objects_)
            , objects_idx_(other.objects_idx_) {
            other.memory_resource_ = nullptr;
            other.reset_fields();
#ifdef __ENABLE_TESTS_MEASUREMENTS__
            rtt_test::move_ctor_++;
#endif
        }

        rtt(std::allocator_arg_t, std::pmr::memory_resource* resource, rtt&& other) noexcept
            : memory_resource_(check_resource(resource))
            , data_(nullptr)
            , objects_(nullptr)
            , objects_idx_(0) {
            // Only same-arena move is supported (allow moved-from source).
            assert((resource == other.memory_resource_ || other.memory_resource_ == nullptr)
                   && "Cross-arena RTT migration is not supported");

            alloc_size_ = other.alloc_size_;
            alloc_align_ = other.alloc_align_;
            data_ = other.data_;
            objects_ = other.objects_;
            objects_idx_ = other.objects_idx_;

            other.memory_resource_ = nullptr;
            other.reset_fields();

#ifdef __ENABLE_TESTS_MEASUREMENTS__
            rtt_test::move_ctor_++;
#endif
        }
        rtt(const rtt& other) = delete;
        rtt(rtt& other) = delete;
        ~rtt() {
            clear();
#ifdef __ENABLE_TESTS_MEASUREMENTS__
            rtt_test::dtor_++;
#endif
        }

        rtt& operator=(rtt&& other) noexcept {
            if (this == &other) return *this;

            assert((memory_resource_ == other.memory_resource_ || memory_resource_ == nullptr)
                   && "Cross-arena RTT move assignment is not supported");

            clear();

            memory_resource_ = other.memory_resource_;
            alloc_size_ = other.alloc_size_;
            alloc_align_ = other.alloc_align_;
            data_ = other.data_;
            objects_ = other.objects_;
            objects_idx_ = other.objects_idx_;

            other.memory_resource_ = nullptr;
            other.reset_fields();

#ifdef __ENABLE_TESTS_MEASUREMENTS__
            rtt_test::move_operator_++;
#endif

            return *this;
        }

        rtt& operator=(const rtt& other) = delete;
        rtt& operator=(rtt& other) = delete;

        template<typename T>
        const T& get(std::size_t index) const {
            static_assert(!std::is_reference_v<T> && !std::is_void_v<T>,
                          "rtt::get<T>: T must not be a reference or void");
            return get_by_offset<T>(offset(index));
        }

        template<typename T>
        T& get(std::size_t index) {
            static_assert(!std::is_reference_v<T> && !std::is_void_v<T>,
                          "rtt::get<T>: T must not be a reference or void");
            return get_by_offset<T>(offset(index));
        }

        std::size_t size() const noexcept {
            return objects_idx_;
        }

        bool empty() const noexcept {
            return objects_idx_ == 0;
        }

        template<typename... Args>
        static constexpr std::size_t body_align() noexcept {
            return getMaxAlign<objects_t, actor_zeta::type_traits::decay_t<Args>...>();
        }

        template<typename... Args>
        static constexpr std::size_t body_size() noexcept {
            constexpr std::size_t sz = getSize<0, actor_zeta::type_traits::decay_t<Args>...>();
            constexpr std::size_t aligned_capacity = align_up(sz, alignof(objects_t));
            return aligned_capacity + sizeof...(Args) * sizeof(objects_t);
        }

        // Constructs payload inside caller-owned storage (e.g. trailing bytes of a message block).
        // memory_resource_ stays nullptr so clear() destroys elements without freeing the buffer.
        template<typename... Args>
        void construct_in_place(void* storage, Args&&... args) {
            constexpr std::size_t sz = getSize<0, actor_zeta::type_traits::decay_t<Args>...>();
            constexpr std::size_t aligned_capacity = align_up(sz, alignof(objects_t));
            memory_resource_ = nullptr;
            alloc_size_ = 0;
            alloc_align_ = alignof(std::max_align_t);
            data_ = static_cast<char*>(storage);
            objects_ = static_cast<objects_t*>(static_cast<void*>(data_ + aligned_capacity));
            objects_idx_ = 0;

            std::size_t volume = 0;
#ifdef __cpp_exceptions
            try {
                (push_back_no_realloc(std::forward<Args>(args), volume, sz), ...);
            } catch (...) {
                clear();
                reset_fields();
                throw;
            }
#else
            (push_back_no_realloc(std::forward<Args>(args), volume, sz), ...);
#endif
        }

        std::pmr::memory_resource* memory_resource() const noexcept {
            return memory_resource_;
        }
    };

    static_assert(std::is_nothrow_move_constructible_v<rtt>,
                  "rtt must be nothrow move-constructible");
    static_assert(std::is_nothrow_move_assignable_v<rtt>,
                  "rtt must be nothrow move-assignable");

    template<std::size_t I, class List>
    auto get(rtt& r) -> typename type_traits::type_list_at_t<List, I> {
        using requested_type = typename type_traits::type_list_at_t<List, I>;
        using decay_type = typename type_traits::decay_t<requested_type>;

        if constexpr (std::is_lvalue_reference_v<requested_type>) {
            return r.get<decay_type>(I);
        } else {
            return std::move(r.get<decay_type>(I));
        }
    }

}} // namespace actor_zeta::detail
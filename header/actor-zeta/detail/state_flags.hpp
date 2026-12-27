#pragma once

#include <bit>
#include <cstdint>

namespace actor_zeta::detail::state_flags {

    // Bit flags for shared_state synchronization (Last-One-Out pattern)

    inline constexpr std::uint8_t empty            = 0b0000'0000;  // initial state
    inline constexpr std::uint8_t value_set        = 0b0000'0001;  // value has been written
    inline constexpr std::uint8_t error_set        = 0b0000'0010;  // error has been written
    inline constexpr std::uint8_t consumed         = 0b0000'0100;  // result has been taken
    inline constexpr std::uint8_t promise_released  = 0b0000'1000;  // promise side released
    inline constexpr std::uint8_t future_released   = 0b0001'0000;  // future side released
    inline constexpr std::uint8_t promise_finalizing = 0b0010'0000; // producer in final_suspend (prevents race)
    inline constexpr std::uint8_t cancel_requested  = 0b0100'0000;  // cooperative consumer->producer cancel flag

    // Composite masks
    inline constexpr std::uint8_t result_set    = value_set | error_set;

    // Each flag must be a single distinct bit.
    static_assert(std::has_single_bit(value_set));
    static_assert(std::has_single_bit(error_set));
    static_assert(std::has_single_bit(consumed));
    static_assert(std::has_single_bit(promise_released));
    static_assert(std::has_single_bit(future_released));
    static_assert(std::has_single_bit(promise_finalizing));
    static_assert(std::has_single_bit(cancel_requested));
    static_assert((value_set | error_set | consumed | promise_released |
                   future_released | promise_finalizing | cancel_requested) ==
                  (value_set + error_set + consumed + promise_released +
                   future_released + promise_finalizing + cancel_requested),
                  "state_flags bits must be pairwise disjoint");

} // namespace actor_zeta::detail::state_flags

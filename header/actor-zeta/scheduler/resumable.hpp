#pragma once

#include <cstddef>
#include <type_traits>

namespace actor_zeta {

    using max_throughput_t = size_t;

    namespace scheduler {

        enum class resume_result {
            resume,
            awaiting,
            done,
            shutdown
        };

        struct resume_info {
            resume_result result;
            // Work the step did: messages taken plus chains continued after a settled co_await.
            // Zero is an idle poll.
            size_t handled;

            resume_info() noexcept
                : result(resume_result::done)
                , handled(0) {
            }

            resume_info(resume_result r, size_t processed = 0) noexcept
                : result(r)
                , handled(processed) {
            }

            operator resume_result() const noexcept {
                return result;
            }
        };

        static_assert(std::is_trivially_copyable_v<resume_info>,
                      "resume_info must be trivially copyable");
        static_assert(std::is_standard_layout_v<resume_info>,
                      "resume_info must be standard-layout");

    } // namespace scheduler
} // namespace actor_zeta
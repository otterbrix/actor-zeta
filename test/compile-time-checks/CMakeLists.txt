# Negative compile-fail tests for compile-time invariants enforced by static_assert/concepts.

set(CURRENT_TEST_NAME tests_compile_time_checks)

function(az_expect_compile_fail NAME SOURCE EXPECTED_MSG DESC)
    try_compile(AZ_CT_COMPILES_${NAME}
        "${CMAKE_CURRENT_BINARY_DIR}/try_${NAME}"
        SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/${SOURCE}"
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${PROJECT_SOURCE_DIR}/header"
        CXX_STANDARD ${CMAKE_CXX_STANDARD}
        CXX_STANDARD_REQUIRED YES
        OUTPUT_VARIABLE AZ_CT_LOG_${NAME})
    if (AZ_CT_COMPILES_${NAME})
        message(FATAL_ERROR "Compile-fail test '${NAME}' unexpectedly compiled: ${DESC}")
    endif ()
    string(FIND "${AZ_CT_LOG_${NAME}}" "${EXPECTED_MSG}" AZ_CT_MATCH_${NAME})
    if (AZ_CT_MATCH_${NAME} EQUAL -1)
        message(FATAL_ERROR
            "Compile-fail test '${NAME}' failed, but not with expected message '${EXPECTED_MSG}':\n${AZ_CT_LOG_${NAME}}")
    endif ()
endfunction()

az_expect_compile_fail(send_unrelated_actor send_unrelated_actor.cpp
    "ActorPtr is unrelated to the method's Actor class"
    "send(b.get(), &ActorA::ping) must be rejected when ActorB is unrelated to ActorA")

az_expect_compile_fail(dispatch_const_ref dispatch_const_ref.cpp
    "const lvalue reference parameters (const T&) are not allowed"
    "dispatch() must reject methods taking const T& parameters")

az_expect_compile_fail(dispatch_rvalue_ref dispatch_rvalue_ref.cpp
    "rvalue reference parameters (T&&) are not allowed"
    "dispatch() must reject methods taking T&& parameters")

az_expect_compile_fail(dispatch_traits_duplicate dispatch_traits_duplicate.cpp
    "must not list the same method pointer more than once"
    "dispatch_traits must reject duplicate method pointers")

az_expect_compile_fail(dispatch_traits_non_const_ref dispatch_traits_non_const_ref.cpp
    "must not have non-const lvalue reference parameters (T&)"
    "dispatch_traits must reject methods taking non-const T& parameters")

add_executable(${CURRENT_TEST_NAME} positive.cpp)
target_link_libraries(${CURRENT_TEST_NAME} PRIVATE actor-zeta)

set_target_properties(${CURRENT_TEST_NAME}
    PROPERTIES
    CXX_STANDARD ${CMAKE_CXX_STANDARD}
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

add_test(NAME ${CURRENT_TEST_NAME} COMMAND ${CURRENT_TEST_NAME})

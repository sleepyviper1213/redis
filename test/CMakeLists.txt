# The test tree mirrors src/: a failure's path says which module and component
# it came from before you open anything.
#
#     <module>/<group>/<component>.test.cpp
#
# Helpers shared by more than one suite live in support/, declared in a .hpp and
# defined in a .cpp, and are compiled once into an object library that the
# executables link. An object library rather than a static one: the crash
# reporter installs itself from a static initialiser, which nothing references,
# so a linker pulling from an archive would leave it out.

include(Catch)

# Support for the unit tests. Suites include it as "support/<name>.hpp".
add_library(redis_unit_support OBJECT
    support/captured_log.cpp
    support/command_server.cpp
    support/crash_report_windows.cpp
    support/loopback.cpp
    support/temp_file.cpp
    support/wait.cpp
)
target_link_libraries(redis_unit_support PUBLIC
    Catch2::Catch2
    redis::server_lib)
target_include_directories(redis_unit_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
set_warnings(redis_unit_support)
enable_coverage(redis_unit_support)

# Unit tests: in-process, no network, run by CTest.
add_executable(redis_unit_test
    unit/logging.setup.cpp

    unit/core/chrono/deadline_timer.test.cpp
    unit/core/chrono/elapsed_timer.test.cpp
    unit/core/chrono/saturating_duration.test.cpp
    unit/core/chrono/wall_clock.test.cpp
    unit/core/logging/lifecycle.test.cpp
    unit/core/stdexec_ext/every.test.cpp
    unit/core/stdexec_ext/watchdog.test.cpp
    unit/core/stdexec_ext/retry.test.cpp
    unit/core/stdexec_ext/supervise.test.cpp
    unit/core/stdexec_ext/task.test.cpp
    unit/common/store/simple_dynamic_string.test.cpp
    unit/core/error/failure_note.test.cpp
    unit/core/error/verify.test.cpp
    unit/core/utils/badge.test.cpp
    unit/core/utils/function_ref.test.cpp
    unit/core/utils/checked.test.cpp
    unit/core/utils/glob.test.cpp
    unit/core/utils/indirect.test.cpp
    unit/core/utils/move_only_function.test.cpp
    unit/core/utils/parse_number.test.cpp
    unit/core/utils/ring_buffer.test.cpp
    unit/core/utils/saturating.test.cpp
    unit/core/utils/scope_guard.test.cpp
    unit/core/utils/scoped_value_rollback.test.cpp

    unit/common/resp/format_spec.test.cpp
    unit/common/resp/parser.test.cpp
    unit/common/resp/request.test.cpp
    unit/common/store/allocator.test.cpp
    unit/common/store/default_allocator.test.cpp
    unit/common/store/database.test.cpp
    unit/common/store/eviction.test.cpp
    unit/server/persistence/aof.test.cpp
    unit/server/diagnostics/command_watchdog.test.cpp
    unit/server/diagnostics/unwind.test.cpp
    unit/server/commands/config.test.cpp
    unit/server/commands/expiry.test.cpp
    unit/server/commands/handler.test.cpp
    unit/server/commands/hash.test.cpp
    unit/server/commands/info.test.cpp
    unit/server/commands/keyspace.test.cpp
    unit/server/commands/list.test.cpp
    unit/server/commands/maxmemory.test.cpp
    unit/server/commands/reply.test.cpp
    unit/server/commands/set.test.cpp
    unit/server/commands/set_ttl.test.cpp
    unit/server/commands/string.test.cpp
    unit/server/net/conversation.test.cpp
    unit/server/net/executor.test.cpp
    unit/server/net/guard.test.cpp
    unit/server/net/io_config.test.cpp
    unit/server/net/net_error.test.cpp
    unit/server/net/net_error_debug.test.cpp
    unit/server/net/pipeline.test.cpp
    unit/server/net/listener.test.cpp
    unit/server/net/session.test.cpp
    unit/server/persistence/persist_error.test.cpp
    unit/server/persistence/persist_error_debug.test.cpp
    unit/core/os/child_process.test.cpp
    unit/core/os/sandbox.test.cpp
    unit/core/os/save_file.test.cpp
    unit/server/persistence/snapshot.test.cpp
)
if(REDIS_USE_JEMALLOC)
    target_sources(redis_unit_test PRIVATE
        unit/core/jemalloc_allocator.test.cpp)
endif()
target_link_libraries(redis_unit_test PRIVATE
    Catch2::Catch2WithMain
    ctre::ctre
    redis_unit_support
    redis::server_lib)
set_warnings(redis_unit_test)
enable_coverage(redis_unit_test)
copy_sanitizer_runtime(redis_unit_test)
# Each Catch2 tag is also a CTest label: tests that wait on the real clock are
# tagged [timing], and the sanitizer test presets exclude that label (DX-93).
if(WIN32)
    # Windows cannot fork, so BGSAVE is unavailable there.
    catch_discover_tests(redis_unit_test TEST_SPEC "~[fork]" ADD_TAGS_AS_LABELS)
else()
    catch_discover_tests(redis_unit_test ADD_TAGS_AS_LABELS)
endif()

# Fuzz harnesses for the parsers; their corpus replay runs under CTest in every
# preset (DX-86, #51).
add_subdirectory(fuzz)

# Integration tests: drive a running redis_server through hiredis, the C client
# real applications use. Run via scripts/test/test_server.sh, which starts the server.
add_library(redis_integration_support OBJECT
    support/redis_fixture.cpp
    support/test_client.cpp
)
target_link_libraries(redis_integration_support PUBLIC
    Catch2::Catch2
    hiredis::hiredis
    redis::server_lib)
if(WIN32)
    # A static hiredis does not carry its Windows sockets dependency.
    target_link_libraries(redis_integration_support PUBLIC ws2_32)
endif()
target_include_directories(redis_integration_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
set_warnings(redis_integration_support)

add_executable(redis_integration_test
    integration/appendfsync_bound.test.cpp
    integration/crash_report.test.cpp
    integration/del.test.cpp
    integration/expiry.test.cpp
    integration/expiry_restart.test.cpp
    integration/failfast_save.test.cpp
    integration/get.test.cpp
    integration/ping_pong.test.cpp
    integration/save.test.cpp
    integration/set.test.cpp
)
target_link_libraries(redis_integration_test
    PRIVATE
    Catch2::Catch2WithMain
    redis_integration_support)
copy_sanitizer_runtime(redis_integration_test)

# Stress test: many clients checking every reply against a model, plus
# fragmented and malformed input. Run via scripts/test/stress_server.sh, or directly
# against a running server. Unlike redis-benchmark it verifies the replies, and
# on a failure names the client, the request and the first wrong byte.
add_executable(redis_stress_test stress/stress.cpp stress/linearizability.cpp)
target_link_libraries(redis_stress_test
    PRIVATE
    hiredis::hiredis
    CLI11::CLI11
    Threads::Threads
    fmt::fmt)
if(WIN32)
    target_link_libraries(redis_stress_test PRIVATE ws2_32)
endif()
if(boost_asio_FOUND)
    target_link_libraries(redis_stress_test PRIVATE Boost::asio)
else()
    target_link_libraries(redis_stress_test PRIVATE Boost::thread Boost::system)
endif()
target_compile_definitions(redis_stress_test PRIVATE BOOST_ASIO_NO_DEPRECATED)
set_warnings(redis_stress_test)
copy_sanitizer_runtime(redis_stress_test)

# The stress test's own checks, which need no server: run by CTest, so a
# checker that accepts everything cannot make a stress run pass.
add_executable(redis_stress_check_test
    stress/linearizability.test.cpp
    stress/linearizability.cpp)
target_link_libraries(redis_stress_check_test PRIVATE Catch2::Catch2WithMain)
set_warnings(redis_stress_check_test)
copy_sanitizer_runtime(redis_stress_check_test)
catch_discover_tests(redis_stress_check_test)

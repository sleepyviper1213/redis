# The server: command execution, the typed keyspace, snapshot persistence and
# the TCP front end.
# Everything except main() is a library so the command and session logic can be
# unit tested without opening sockets.
add_library(
    redis_server_lib STATIC
    commands/handler.cpp
    commands/hash.cpp
    commands/keyspace.cpp
    commands/list.cpp
    commands/server.cpp
    commands/set.cpp
    commands/string.cpp

    diagnostics/current_command.cpp
    diagnostics/command_watchdog.cpp
    net/detail/accept_loop.cpp
    net/detail/admission.cpp
    net/detail/close_socket_on_stop.cpp
    net/detail/conversation.cpp
    net/executor.cpp
    net/guard.cpp
    net/net_error.cpp
    net/detail/pipeline.cpp
    redis_server.cpp
    server_error.cpp
    net/detail/session.cpp
    net/listener.cpp

    persistence/append_only_file.cpp
    persistence/persist_error.cpp
    persistence/snapshot_manager.cpp
    persistence/detail/aof_replay.cpp
    persistence/detail/snapshot.cpp
)

add_library(redis::server_lib ALIAS redis_server_lib)

if(WIN32)
    # Asio's Windows sockets; 0x0A00 is Windows 10.
    target_compile_definitions(redis_server_lib PUBLIC _WIN32_WINNT=0x0A00)
    target_link_libraries(redis_server_lib PUBLIC ws2_32 mswsock)
else()
    target_sources(redis_server_lib PRIVATE diagnostics/crash_posix.cpp)
endif()

target_compile_definitions(redis_server_lib PUBLIC BOOST_ASIO_NO_DEPRECATED)
target_link_libraries(redis_server_lib PUBLIC redis::common CLI11::CLI11
    STDEXEC::stdexec
    Threads::Threads)

if(boost_asio_FOUND)
    target_link_libraries(redis_server_lib PUBLIC Boost::asio)
else()
    target_link_libraries(redis_server_lib PUBLIC Boost::thread Boost::system)
endif()

# Keyspace hash map: absl (default), boost or std. Build each into its own
# tree to compare them, e.g. cmake --preset <p> -DREDIS_KEYSPACE_MAP=boost
set(REDIS_KEYSPACE_MAP "absl" CACHE STRING "Keyspace map: absl, boost or std")
set_property(CACHE REDIS_KEYSPACE_MAP PROPERTY STRINGS boost absl std)
if(REDIS_KEYSPACE_MAP STREQUAL "absl")
    find_package(absl CONFIG REQUIRED)
    target_link_libraries(redis_server_lib PUBLIC absl::flat_hash_map absl::hash)
    target_compile_definitions(redis_server_lib PUBLIC REDIS_KEYSPACE_MAP_ABSL)
elseif(REDIS_KEYSPACE_MAP STREQUAL "std")
    target_compile_definitions(redis_server_lib PUBLIC REDIS_KEYSPACE_MAP_STD)
elseif(NOT REDIS_KEYSPACE_MAP STREQUAL "boost")
    message(FATAL_ERROR "REDIS_KEYSPACE_MAP must be boost, absl or std")
endif()

# Set table: segmented (default, ADR-0016: member segments plus an index table),
# dense (the same on one vector), std (node-based), absl (flat, SPOP walks) or
# convert (flat until the first SPOP, then node-based). The experiment is in
# docs/features/data_types/flat_hash_set_experiment.md. The wrapper is the same
# for all of them, so absl and unordered_dense are always linked.
set(REDIS_SET_TABLE "segmented" CACHE STRING "Set table: std, absl, convert, dense or segmented")
option(REDIS_SPECULATIVE_READ
       "Where Asio does not use epoll, read with async_read_some (tries a recv first) instead of async_wait then read_some (TC-349). No effect on epoll, which always reads in place."
       OFF)
if(REDIS_SPECULATIVE_READ)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(WARNING "REDIS_SPECULATIVE_READ has no effect on Linux (epoll)")
    endif()
    target_compile_definitions(redis_server_lib PUBLIC REDIS_SPECULATIVE_READ)
endif()
set_property(CACHE REDIS_SET_TABLE PROPERTY STRINGS std absl convert dense segmented)
find_package(absl CONFIG REQUIRED)
find_package(unordered_dense CONFIG REQUIRED)
target_link_libraries(redis_server_lib PUBLIC absl::flat_hash_set absl::hash
    unordered_dense::unordered_dense)
if(REDIS_SET_TABLE STREQUAL "absl")
    target_compile_definitions(redis_server_lib PUBLIC REDIS_SET_TABLE_ABSL)
elseif(REDIS_SET_TABLE STREQUAL "convert")
    target_compile_definitions(redis_server_lib PUBLIC REDIS_SET_TABLE_CONVERT)
elseif(REDIS_SET_TABLE STREQUAL "dense")
    target_compile_definitions(redis_server_lib PUBLIC REDIS_SET_TABLE_DENSE)
elseif(REDIS_SET_TABLE STREQUAL "std")
    target_compile_definitions(redis_server_lib PUBLIC REDIS_SET_TABLE_STD)
elseif(NOT REDIS_SET_TABLE STREQUAL "segmented")
    message(FATAL_ERROR "REDIS_SET_TABLE must be std, absl, convert, dense or segmented")
endif()

set_warnings(redis_server_lib)
enable_hardening(redis_server_lib)
enable_coverage(redis_server_lib)

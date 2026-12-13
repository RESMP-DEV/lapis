# Service-owned attention policy has no GUI, protocol or terminal dependency.
add_library(lapis_attention STATIC src/attention.cpp)
target_link_libraries(lapis_attention PRIVATE lapis_project_options)
target_include_directories(lapis_attention PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
if(BUILD_TESTING)
    add_executable(lapis_attention_tests tests/attention_test.cpp)
    target_link_libraries(lapis_attention_tests PRIVATE lapis_project_options lapis_attention)
    add_test(NAME attention-state COMMAND lapis_attention_tests)
    set_tests_properties(attention-state PROPERTIES TIMEOUT 10)
endif()

find_package(Qt6 6.11.2 EXACT REQUIRED COMPONENTS Core Network)

# Shared POSIX lifetime primitives; PTY ownership remains in the service.
# Desktop helper processes may reuse the process-group guard without owning PTYs.
# The service and the desktop write their owner-only files through private_file.
add_library(lapis_session_platform STATIC
    src/platform/posix/unique_fd.cpp src/platform/posix/process_group_guard.cpp
    src/platform/posix/private_file.cpp src/platform/posix/executable.cpp)
target_link_libraries(lapis_session_platform PRIVATE lapis_project_options PUBLIC Qt6::Core)
target_include_directories(lapis_session_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")

if(BUILD_TESTING)
    add_executable(lapis_session_platform_tests tests/unique_fd_test.cpp)
    target_link_libraries(lapis_session_platform_tests PRIVATE
        lapis_project_options lapis_session_platform)
    add_test(NAME session-platform-ownership COMMAND lapis_session_platform_tests)
    set_tests_properties(session-platform-ownership PROPERTIES TIMEOUT 10)
    add_executable(lapis_private_file_tests tests/private_file_test.cpp)
    target_link_libraries(lapis_private_file_tests PRIVATE
        lapis_project_options lapis_session_platform)
    add_test(NAME session-private-file COMMAND lapis_private_file_tests)
    set_tests_properties(session-private-file PROPERTIES TIMEOUT 10
        ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endif()

# Durable attention audit of asked and resolved requests; journals written by
# older services, decisions included, stay readable. POSIX file ownership
# only; no GUI, protocol or terminal dependency.
add_library(lapis_attention_journal STATIC src/attention_journal.cpp src/attention_audit.cpp)
target_link_libraries(lapis_attention_journal PRIVATE lapis_project_options
    lapis_session_platform
    PUBLIC lapis_attention)
target_include_directories(lapis_attention_journal PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")

if(BUILD_TESTING)
    add_executable(lapis_attention_journal_tests tests/attention_journal_test.cpp)
    target_link_libraries(lapis_attention_journal_tests PRIVATE
        lapis_project_options lapis_attention_journal)
    add_test(NAME attention-journal COMMAND lapis_attention_journal_tests)
    set_tests_properties(attention-journal PROPERTIES TIMEOUT 20)
    add_executable(lapis_attention_audit_tests tests/attention_audit_test.cpp)
    target_link_libraries(lapis_attention_audit_tests PRIVATE
        lapis_project_options lapis_attention_journal)
    add_test(NAME attention-audit COMMAND lapis_attention_audit_tests)
    set_tests_properties(attention-audit PROPERTIES TIMEOUT 20)
endif()

# The production adapter is part of every normal build. Bootstrap its pinned
# external dependency once; do not silently omit behavior when it is missing.
include("${PROJECT_SOURCE_DIR}/cmake/Ghostty.cmake")
add_library(lapis_terminal STATIC src/terminal/terminal.cpp)
target_link_libraries(lapis_terminal PRIVATE lapis_project_options lapis_ghostty_vt)
target_include_directories(lapis_terminal PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

if(BUILD_TESTING)
    add_executable(lapis_terminal_tests tests/terminal/terminal_test.cpp)
    target_link_libraries(lapis_terminal_tests PRIVATE lapis_project_options lapis_terminal)
    add_test(NAME terminal-behavior COMMAND lapis_terminal_tests)
    set_tests_properties(terminal-behavior PROPERTIES TIMEOUT 30)

    add_executable(lapis_rewidth_tests tests/rewidth_test.cpp)
    target_include_directories(lapis_rewidth_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(lapis_rewidth_tests PRIVATE lapis_project_options lapis_terminal)
    add_test(NAME claude-rewidth COMMAND lapis_rewidth_tests)
    set_tests_properties(claude-rewidth PROPERTIES TIMEOUT 30)
endif()

set(CMAKE_AUTOMOC ON)
add_library(lapis_session_launch STATIC src/launch_spec.cpp src/platform/posix/local_endpoint.cpp)
target_include_directories(lapis_session_launch PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(lapis_session_launch PRIVATE lapis_project_options PUBLIC lapis_terminal Qt6::Core)
add_library(lapis_local_protocol STATIC src/transport/local_protocol.cpp src/transport/attention_protocol.cpp src/session_descriptor.cpp src/agent_checkpoint.cpp src/terminal_hooks.cpp)
target_include_directories(lapis_local_protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(lapis_local_protocol
    PRIVATE lapis_project_options lapis_session_platform lapis_session_launch
    PUBLIC lapis_terminal lapis_attention Qt6::Core)
# The hook relay python3 runs for a local Codex agent's notify program and
# for agents on other machines (the desktop), compiled in as text.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/terminal_hook_relay.py)
file(READ src/terminal_hook_relay.py LAPIS_TERMINAL_HOOK_RELAY)
configure_file(src/terminal_hook_relay.hpp.in
    "${CMAKE_CURRENT_BINARY_DIR}/generated/terminal_hook_relay.hpp" @ONLY)
add_library(lapis_terminal_hook_relay INTERFACE)
target_include_directories(lapis_terminal_hook_relay INTERFACE
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
# The aliases a lapis Shell runs in place of its CLIs (shell_alias.hpp): part
# of the service binary, which they run, and of its tests. The source is
# compiled into each, which links what the rest of the service needs already.
add_library(lapis_shell_alias INTERFACE)
target_sources(lapis_shell_alias INTERFACE src/shell_alias.cpp)
target_include_directories(lapis_shell_alias INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_library(lapis_pty_process STATIC src/platform/posix/pty_process.cpp src/platform/posix/pty_process.hpp)
target_link_libraries(lapis_pty_process PRIVATE lapis_project_options PUBLIC lapis_session_platform lapis_terminal lapis_session_launch Qt6::Core)
add_library(lapis_history STATIC src/history_store.cpp src/history_worker.cpp)
target_link_libraries(lapis_history PRIVATE lapis_project_options lapis_session_platform
    PUBLIC lapis_local_protocol lapis_terminal Qt6::Core)
target_include_directories(lapis_history PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_executable(lapis_session_service src/session_service.cpp src/service_options.cpp)
target_link_libraries(lapis_session_service PRIVATE lapis_project_options
    lapis_session_platform lapis_session_launch lapis_terminal lapis_attention
    lapis_local_protocol lapis_shell_alias lapis_pty_process lapis_history
    lapis_attention_journal lapis_terminal_hook_relay Qt6::Core Qt6::Network)
if(BUILD_TESTING)
    add_executable(lapis_history_store_tests tests/history_store_test.cpp)
    target_link_libraries(lapis_history_store_tests PRIVATE lapis_project_options lapis_history)
    add_test(NAME history-store COMMAND lapis_history_store_tests)
    set_tests_properties(history-store PROPERTIES TIMEOUT 20)
    add_executable(lapis_launch_spec_tests tests/launch_spec_test.cpp)
    target_link_libraries(lapis_launch_spec_tests PRIVATE lapis_project_options lapis_session_launch)
    add_test(NAME launch-spec COMMAND lapis_launch_spec_tests)
    set_tests_properties(launch-spec PROPERTIES TIMEOUT 10)
    add_executable(lapis_session_descriptor_tests tests/session_descriptor_test.cpp)
    target_link_libraries(lapis_session_descriptor_tests PRIVATE lapis_project_options lapis_local_protocol)
    add_test(NAME session-descriptor COMMAND lapis_session_descriptor_tests)
    set_tests_properties(session-descriptor PROPERTIES TIMEOUT 10)
    add_executable(lapis_agent_checkpoint_tests tests/agent_checkpoint_test.cpp)
    target_link_libraries(lapis_agent_checkpoint_tests PRIVATE lapis_project_options lapis_local_protocol)
    add_test(NAME agent-checkpoint COMMAND lapis_agent_checkpoint_tests)
    set_tests_properties(agent-checkpoint PROPERTIES TIMEOUT 10)
    add_executable(lapis_terminal_hooks_tests tests/terminal_hooks_test.cpp)
    target_link_libraries(lapis_terminal_hooks_tests PRIVATE lapis_project_options lapis_local_protocol)
    add_test(NAME terminal-hooks COMMAND lapis_terminal_hooks_tests)
    set_tests_properties(terminal-hooks PROPERTIES TIMEOUT 10)
    add_executable(lapis_attention_protocol_tests tests/attention_protocol_test.cpp)
    target_link_libraries(lapis_attention_protocol_tests PRIVATE lapis_project_options lapis_local_protocol)
    add_test(NAME attention-protocol COMMAND lapis_attention_protocol_tests)
    set_tests_properties(attention-protocol PROPERTIES TIMEOUT 10)
    add_executable(lapis_attention_service_tests tests/attention_service_test.cpp)
    target_link_libraries(lapis_attention_service_tests PRIVATE lapis_project_options
        lapis_session_platform lapis_session_launch lapis_terminal lapis_attention
        lapis_local_protocol lapis_shell_alias lapis_pty_process lapis_history
        lapis_attention_journal lapis_terminal_hook_relay lapis_claude_adapter Qt6::Core
        Qt6::Network)
    target_include_directories(lapis_attention_service_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME attention-service COMMAND lapis_attention_service_tests)
    set_tests_properties(attention-service PROPERTIES TIMEOUT 20)
    # A lapis Shell through the real service, in its own binary: it compiles
    # the service translation unit, as the attention service test does.
    add_executable(lapis_shell_service_tests tests/shell_service_test.cpp)
    target_link_libraries(lapis_shell_service_tests PRIVATE lapis_project_options
        lapis_session_platform lapis_session_launch lapis_terminal lapis_attention
        lapis_local_protocol lapis_shell_alias lapis_pty_process lapis_history
        lapis_attention_journal lapis_terminal_hook_relay lapis_claude_adapter Qt6::Core
        Qt6::Network)
    target_include_directories(lapis_shell_service_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME shell-service COMMAND lapis_shell_service_tests)
    set_tests_properties(shell-service PROPERTIES TIMEOUT 20)
    # What the alias tests share (tests/shell_alias_support.hpp).
    # It names the alias's functions only: the test binary links them, with
    # the alias's source, through lapis_shell_alias.
    add_library(lapis_shell_alias_test_support STATIC tests/shell_alias_support.cpp)
    target_link_libraries(lapis_shell_alias_test_support PRIVATE lapis_project_options
        lapis_local_protocol lapis_session_platform Qt6::Core)
    target_include_directories(lapis_shell_alias_test_support PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_executable(lapis_shell_alias_tests tests/shell_alias_test.cpp)
    target_link_libraries(lapis_shell_alias_tests PRIVATE lapis_project_options
        lapis_shell_alias_test_support lapis_shell_alias lapis_claude_adapter lapis_local_protocol
        lapis_session_platform Qt6::Core)
    add_test(NAME shell-alias COMMAND lapis_shell_alias_tests)
    set_tests_properties(shell-alias PROPERTIES TIMEOUT 20)
    add_executable(lapis_local_protocol_tests tests/local_protocol_test.cpp)
    target_link_libraries(lapis_local_protocol_tests PRIVATE lapis_project_options lapis_local_protocol)
    add_test(NAME local-protocol COMMAND lapis_local_protocol_tests)
    set_tests_properties(local-protocol PROPERTIES TIMEOUT 10)
    add_executable(lapis_pty_process_tests tests/pty_process_test.cpp)
    target_link_libraries(lapis_pty_process_tests PRIVATE lapis_project_options lapis_pty_process)
    add_test(NAME pty-process COMMAND lapis_pty_process_tests)
    # The expanded process/guard fixtures take about 14 seconds under TSan
    # on the reference Mac; individual event-loop waits remain bounded.
    set_tests_properties(pty-process PROPERTIES TIMEOUT 30)
endif()

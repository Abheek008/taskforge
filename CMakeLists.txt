cmake_minimum_required(VERSION 3.25)

# Lets newer CMake versions drop repeated libraries, which Apple's linker warns about.
if(POLICY CMP0156)
    cmake_policy(SET CMP0156 NEW)
endif()

project(TaskForge
    VERSION 0.1.0
    DESCRIPTION "A durable background job queue built with C++20 and PostgreSQL"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TASKFORGE_WARNINGS_AS_ERRORS "Treat warnings in TaskForge code as errors" OFF)
set(TASKFORGE_SANITIZERS "" CACHE STRING "Sanitizers to enable, for example address,undefined or thread")

# Set before the dependencies so that libraries built from source are covered too.
if(TASKFORGE_SANITIZERS)
    add_compile_options(-fsanitize=${TASKFORGE_SANITIZERS} -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${TASKFORGE_SANITIZERS})
endif()

include(CTest)
include(cmake/Dependencies.cmake)
include(cmake/EmbedMigrations.cmake)
include(cmake/EmbedDashboard.cmake)

# Warning flags for our own targets only, not for third-party code.
add_library(taskforge_warnings INTERFACE)
target_compile_options(taskforge_warnings
    INTERFACE
        -Wall
        -Wextra
        -Wpedantic
        $<$<BOOL:${TASKFORGE_WARNINGS_AS_ERRORS}>:-Werror>
)

add_library(taskforge_core
    src/backoff.cpp
    src/cancellation.cpp
    src/config.cpp
    src/connection.cpp
    src/connection_pool.cpp
    src/enqueue.cpp
    src/handler_registry.cpp
    src/heartbeat.cpp
    src/http_api.cpp
    src/http_server.cpp
    src/job.cpp
    src/job_json.cpp
    src/job_repository.cpp
    src/job_service.cpp
    src/listener.cpp
    src/log.cpp
    src/maintenance.cpp
    src/metrics.cpp
    src/migrate.cpp
    src/worker_pool.cpp
    src/worker_process.cpp
    ${PROJECT_BINARY_DIR}/generated/bundled_migrations.cpp
    ${PROJECT_BINARY_DIR}/generated/dashboard_files.cpp
)

target_include_directories(taskforge_core
    PUBLIC
        ${PROJECT_SOURCE_DIR}/include
    PRIVATE
        ${PROJECT_SOURCE_DIR}/src  # for the generated files
)

target_link_libraries(taskforge_core
    PUBLIC
        libpqxx::pqxx
        nlohmann_json::nlohmann_json
    PRIVATE
        httplib::httplib
        prometheus-cpp::core
        spdlog::spdlog
        taskforge_warnings
)

# Demo handler, shared by the example, the bundled worker and the tests.
add_library(taskforge_email_handler
    examples/email_notification/email_handler.cpp
)

target_include_directories(taskforge_email_handler
    PUBLIC
        ${PROJECT_SOURCE_DIR}/examples
)

target_link_libraries(taskforge_email_handler
    PUBLIC
        taskforge_core
    PRIVATE
        taskforge_warnings
)

add_executable(taskforge_email_example
    examples/email_notification/main.cpp
)

target_link_libraries(taskforge_email_example
    PRIVATE
        taskforge_email_handler
        taskforge_warnings
)

add_executable(taskforge_orders_example
    examples/orders_app/main.cpp
)

target_link_libraries(taskforge_orders_example
    PRIVATE
        taskforge_core
        taskforge_warnings
)

add_executable(taskforge
    src/main.cpp
)

target_link_libraries(taskforge
    PRIVATE
        taskforge_core
        taskforge_email_handler
        taskforge_warnings
)

# Measurements, run by bench/run_all.sh.
add_executable(taskforge_bench
    bench/taskforge_bench.cpp
)

target_link_libraries(taskforge_bench
    PRIVATE
        taskforge_core
        taskforge_warnings
)

if(BUILD_TESTING)
    # A worker program that the crash tests start and kill.
    add_executable(taskforge_test_worker
        tests/support/test_worker.cpp
    )

    target_link_libraries(taskforge_test_worker
        PRIVATE
            taskforge_core
            taskforge_warnings
    )

    add_executable(taskforge_tests
        tests/backoff_test.cpp
        tests/cancellation_test.cpp
        tests/claim_test.cpp
        tests/config_test.cpp
        tests/connection_pool_test.cpp
        tests/crash_test.cpp
        tests/email_handler_test.cpp
        tests/enqueue_test.cpp
        tests/finish_test.cpp
        tests/handler_registry_test.cpp
        tests/heartbeat_test.cpp
        tests/http_api_test.cpp
        tests/job_json_test.cpp
        tests/job_test.cpp
        tests/listener_test.cpp
        tests/log_test.cpp
        tests/metrics_test.cpp
        tests/migrate_test.cpp
        tests/model_test.cpp
        tests/network_test.cpp
        tests/reaper_test.cpp
        tests/schema_test.cpp
        tests/support/test_database.cpp
        tests/worker_pool_test.cpp
    )

    target_include_directories(taskforge_tests
        PRIVATE
            ${PROJECT_SOURCE_DIR}/tests
            ${PROJECT_SOURCE_DIR}/src  # for log_event.h
    )

    target_link_libraries(taskforge_tests
        PRIVATE
            taskforge_core
            taskforge_email_handler
            taskforge_warnings
            GTest::gtest_main
            httplib::httplib
            spdlog::spdlog
    )

    target_compile_definitions(taskforge_tests
        PRIVATE
            TEST_WORKER_PATH="$<TARGET_FILE:taskforge_test_worker>"
    )
    add_dependencies(taskforge_tests taskforge_test_worker)

    include(GoogleTest)
    gtest_discover_tests(taskforge_tests
        PROPERTIES
            TIMEOUT 120
    )
endif()

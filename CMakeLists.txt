cmake_minimum_required(VERSION 3.25)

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
    src/config.cpp
    src/enqueue.cpp
    src/job.cpp
    src/job_json.cpp
    src/job_repository.cpp
    src/migrate.cpp
    ${PROJECT_BINARY_DIR}/generated/bundled_migrations.cpp
)

target_include_directories(taskforge_core
    PUBLIC
        ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(taskforge_core
    PUBLIC
        libpqxx::pqxx
        nlohmann_json::nlohmann_json
    PRIVATE
        taskforge_warnings
)

add_executable(taskforge
    src/main.cpp
)

target_link_libraries(taskforge
    PRIVATE
        taskforge_core
        taskforge_warnings
)

if(BUILD_TESTING)
    add_executable(taskforge_tests
        tests/claim_test.cpp
        tests/config_test.cpp
        tests/dependencies_test.cpp
        tests/enqueue_test.cpp
        tests/job_json_test.cpp
        tests/job_test.cpp
        tests/migrate_test.cpp
        tests/schema_test.cpp
        tests/support/test_database.cpp
    )

    target_include_directories(taskforge_tests
        PRIVATE
            ${PROJECT_SOURCE_DIR}/tests
    )

    target_link_libraries(taskforge_tests
        PRIVATE
            taskforge_core
            taskforge_warnings
            GTest::gtest_main
            httplib::httplib
            spdlog::spdlog
    )

    include(GoogleTest)
    gtest_discover_tests(taskforge_tests
        PROPERTIES
            TIMEOUT 60
    )
endif()

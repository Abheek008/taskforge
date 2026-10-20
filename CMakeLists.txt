cmake_minimum_required(VERSION 3.25)

project(TaskForge
    VERSION 0.1.0
    DESCRIPTION "A durable background job queue built with C++20 and PostgreSQL"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)

add_library(taskforge_core
    src/job.cpp
)

target_include_directories(taskforge_core
    PUBLIC
        ${PROJECT_SOURCE_DIR}/include
)

target_compile_options(taskforge_core
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

add_executable(taskforge
    src/main.cpp
)

target_link_libraries(taskforge
    PRIVATE
        taskforge_core
)

if(BUILD_TESTING)
    include(FetchContent)

    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.16.0.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )

    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    add_executable(taskforge_tests
        tests/job_test.cpp
    )

    target_link_libraries(taskforge_tests
        PRIVATE
            taskforge_core
            GTest::gtest_main
    )

    include(GoogleTest)
    gtest_discover_tests(taskforge_tests)
endif()

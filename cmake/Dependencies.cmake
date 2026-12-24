# Third-party libraries, pinned by version and SHA-256.
include(FetchContent)

# Homebrew's libpq is "keg-only": it is not linked into /opt/homebrew/lib, so
# FindPostgreSQL cannot see it and find_package(libpqxx) fails. Ask Homebrew
# where it is rather than hardcoding a path. PostgreSQL_ROOT overrides this.
if(APPLE AND NOT PostgreSQL_ROOT AND NOT DEFINED ENV{PostgreSQL_ROOT})
    find_program(TASKFORGE_BREW brew)
    mark_as_advanced(TASKFORGE_BREW)
    if(TASKFORGE_BREW)
        execute_process(
            COMMAND "${TASKFORGE_BREW}" --prefix libpq
            OUTPUT_VARIABLE taskforge_libpq_prefix
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(taskforge_libpq_prefix AND EXISTS "${taskforge_libpq_prefix}/lib")
            set(PostgreSQL_ROOT "${taskforge_libpq_prefix}")
        endif()
    endif()
endif()

# Uses an installed libpqxx 8 if there is one, otherwise builds this version.
FetchContent_Declare(libpqxx
    URL https://github.com/jtv/libpqxx/archive/refs/tags/8.0.2.tar.gz
    URL_HASH SHA256=028c5fba4982e759fe182af1103ccd08b02bb4e1f9f12a551e01d21cac0c4440
    SYSTEM
    FIND_PACKAGE_ARGS 8 CONFIG
)

FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/archive/refs/tags/v3.12.0.tar.gz
    URL_HASH SHA256=4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187
    SYSTEM
)

FetchContent_Declare(spdlog
    URL https://github.com/gabime/spdlog/archive/refs/tags/v1.17.0.tar.gz
    URL_HASH SHA256=d8862955c6d74e5846b3f580b1605d2428b11d97a410d86e2fb13e857cd3a744
    SYSTEM
)

# The API is local HTTP only. Turning off optional features keeps the build
# independent of whichever TLS and compression libraries a machine has.
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(httplib
    URL https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.72.0.tar.gz
    URL_HASH SHA256=9de44ef21c61ed0ab09d2f3d3ee31fb3d51b7c2926c6da4623f409df8ba2f510
    SYSTEM
)

# Only the core library. cpp-httplib serves /metrics, so the bundled web server
# and the push client are not needed.
set(ENABLE_PULL OFF CACHE BOOL "" FORCE)
set(ENABLE_PUSH OFF CACHE BOOL "" FORCE)
set(ENABLE_COMPRESSION OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(GENERATE_PKGCONFIG OFF CACHE BOOL "" FORCE)
FetchContent_Declare(prometheus_cpp
    URL https://github.com/jupp0r/prometheus-cpp/archive/refs/tags/v1.3.0.tar.gz
    URL_HASH SHA256=ac6e958405a29fbbea9db70b00fa3c420e16ad32e1baf941ab233ba031dd72ee
    SYSTEM
)

FetchContent_MakeAvailable(libpqxx nlohmann_json spdlog httplib prometheus_cpp)

if(BUILD_TESTING)
    FetchContent_Declare(googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.16.0.tar.gz
        URL_HASH SHA256=78c676fc63881529bf97bf9d45948d905a66833fbfa5318ea2cd7478cb98f399
        SYSTEM
    )
    FetchContent_MakeAvailable(googletest)
endif()

# Compiles migrations/*.sql into the binary, so that it needs no files at run time.
file(GLOB migration_files CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/migrations/*.sql")
list(SORT migration_files)

set(MIGRATION_ENTRIES "")
set(expected_version 1)
foreach(file IN LISTS migration_files)
    # Re-run CMake when the SQL changes, not only when files are added.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")

    get_filename_component(stem "${file}" NAME_WE)
    if(NOT stem MATCHES "^([0-9][0-9][0-9])_([a-z0-9_]+)$")
        message(FATAL_ERROR "Migration must be named NNN_lower_case.sql: ${file}")
    endif()
    set(name "${CMAKE_MATCH_2}")
    math(EXPR version "1${CMAKE_MATCH_1} - 1000")
    if(NOT version EQUAL expected_version)
        message(FATAL_ERROR "Expected migration ${expected_version}, found ${file}")
    endif()
    math(EXPR expected_version "${expected_version} + 1")

    file(READ "${file}" sql)
    string(APPEND MIGRATION_ENTRIES
        "        {${version}, \"${name}\", R\"taskforge_sql(${sql})taskforge_sql\"},\n")
endforeach()

if(NOT migration_files)
    message(FATAL_ERROR "No migrations found")
endif()

configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/bundled_migrations.cpp.in"
    "${PROJECT_BINARY_DIR}/generated/bundled_migrations.cpp"
    @ONLY
)

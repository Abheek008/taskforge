# Compiles dashboard/ into the binary, so that it needs no files at run time.
set(DASHBOARD_ENTRIES "")
foreach(entry
    "/|index.html|text/html"
    "/style.css|style.css|text/css"
    "/app.js|app.js|text/javascript"
)
    string(REPLACE "|" ";" entry "${entry}")
    list(GET entry 0 path)
    list(GET entry 1 name)
    list(GET entry 2 type)
    set(file "${PROJECT_SOURCE_DIR}/dashboard/${name}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
    file(READ "${file}" content)
    string(APPEND DASHBOARD_ENTRIES
        "        {\"${path}\", \"${type}; charset=utf-8\", R\"taskforge_web(${content})taskforge_web\"},\n")
endforeach()

configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/dashboard_files.cpp.in"
    "${PROJECT_BINARY_DIR}/generated/dashboard_files.cpp"
    @ONLY
)

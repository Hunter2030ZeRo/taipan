# Clang lives in a separate process. Neither this client nor the frontend links it.
find_package(Clang REQUIRED CONFIG)
find_program(TAIPAN_INTEROP_CLANG NAMES clang REQUIRED)

add_executable(taipan-interop src/main.cpp)
target_compile_features(taipan-interop PRIVATE cxx_std_23)
target_include_directories(taipan-interop SYSTEM PRIVATE ${CLANG_INCLUDE_DIRS})
target_link_libraries(taipan-interop PRIVATE libclang)

add_library(taipan_imports src/client.cpp)
target_compile_features(taipan_imports PUBLIC cxx_std_23)
target_include_directories(taipan_imports PUBLIC include ${PROJECT_SOURCE_DIR}/frontend/include)
target_compile_definitions(taipan_imports PRIVATE
    TAIPAN_INTEROP_DEFAULT="$<TARGET_FILE:taipan-interop>"
    TAIPAN_CLANG_DEFAULT="${TAIPAN_INTEROP_CLANG}")
add_dependencies(taipan_imports taipan-interop)
target_link_libraries(taipan-tools PRIVATE taipan_imports)
target_compile_definitions(taipan-tools PRIVATE TAIPAN_IMPORT_HOST)

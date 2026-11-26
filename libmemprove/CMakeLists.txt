cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(Memprove VERSION 0.1.0 LANGUAGES CXX)
    include(CTest)
    add_subdirectory(../frontend frontend)
    add_subdirectory(../tir tir)
endif()
find_package(Threads REQUIRED)
add_library(memprove STATIC
    src/analysis/memory.cpp
    src/analysis/buffer.cpp
    src/analysis/resource.cpp
    src/analysis/aggregate.cpp
    src/analysis/pointer.cpp
    src/analysis/slice.cpp
    src/analysis/array.cpp
    src/analysis/certificate.cpp
)
add_library(taipan::memprove ALIAS memprove)
target_compile_features(memprove PUBLIC cxx_std_23)
set_target_properties(memprove PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(memprove PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(memprove PUBLIC taipan_tir PRIVATE Threads::Threads)
if(MSVC)
    target_compile_options(memprove PRIVATE /W4 /permissive-)
else()
    target_compile_options(memprove PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Lean verifies the model and native rule table at build time only.
# Explicit ON fails if the proof tool or proof itself is unavailable.
set(TAIPAN_MEMPROVE_LEAN "AUTO" CACHE STRING "Lean 4 build-time proof verification: AUTO, ON or OFF")
set_property(CACHE TAIPAN_MEMPROVE_LEAN PROPERTY STRINGS AUTO ON OFF)
if(NOT TAIPAN_MEMPROVE_LEAN MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "TAIPAN_MEMPROVE_LEAN must be AUTO, ON or OFF")
endif()
set(memprove_lean_available FALSE)
if(NOT TAIPAN_MEMPROVE_LEAN STREQUAL "OFF")
    find_program(TAIPAN_LEAN_EXECUTABLE NAMES lean
        HINTS "$ENV{HOME}/.local/share/taipan/toolchains/lean-4.19.0-linux/bin"
        NO_CMAKE_FIND_ROOT_PATH)
    if(TAIPAN_LEAN_EXECUTABLE)
        execute_process(COMMAND ${TAIPAN_LEAN_EXECUTABLE} --version
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/proof"
            RESULT_VARIABLE lean_status OUTPUT_VARIABLE lean_version ERROR_QUIET)
        if(lean_status EQUAL 0 AND lean_version MATCHES "version 4\\.19\\.0,")
            set(memprove_lean_available TRUE)
        endif()
    endif()
endif()

if(memprove_lean_available)
    set(proof_dir ${CMAKE_CURRENT_SOURCE_DIR}/proof)
    set(native_rules ${CMAKE_CURRENT_SOURCE_DIR}/src/analysis/initialization_rules.hpp)
    set(generated_rules ${CMAKE_CURRENT_BINARY_DIR}/initialization_rules.hpp)
    set(verified_stamp ${CMAKE_CURRENT_BINARY_DIR}/initialization_rules.verified)
    add_custom_command(OUTPUT ${verified_stamp}
        BYPRODUCTS ${generated_rules}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run Initialization.lean ${generated_rules}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Permissions.lean
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_rules} ${native_rules}
        COMMAND ${CMAKE_COMMAND} -E touch ${verified_stamp}
        DEPENDS ${proof_dir}/Initialization.lean ${proof_dir}/Permissions.lean ${native_rules}
            ${TAIPAN_LEAN_EXECUTABLE}
        WORKING_DIRECTORY ${proof_dir}
        VERBATIM
        COMMENT "Checking Lean memory theorems and native initialization rules")
    add_custom_target(memprove_lean_verify DEPENDS ${verified_stamp})
    add_dependencies(memprove memprove_lean_verify)
    target_compile_definitions(memprove PRIVATE TAIPAN_MEMPROVE_VERIFIED_RULES=1)
    message(STATUS "libmemprove: native C++ checker, Lean 4.19.0 build-time verification enabled")
elseif(TAIPAN_MEMPROVE_LEAN STREQUAL "ON")
    message(FATAL_ERROR "Lean 4.19.0 host proof toolchain required. Set TAIPAN_LEAN_EXECUTABLE to its lean executable.")
else()
    message(STATUS "libmemprove: native C++ checker, Lean verification not run at build time")
endif()

if(BUILD_TESTING)
    add_executable(memprove_certificate_tests tests/certificate.cpp)
    target_link_libraries(memprove_certificate_tests PRIVATE memprove)
    target_compile_definitions(memprove_certificate_tests PRIVATE
        MEMPROVE_EXPECT_VERIFIED_RULES=$<BOOL:${memprove_lean_available}>)
    add_test(NAME memprove_certificate_pipeline COMMAND memprove_certificate_tests)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_READELF)
        add_test(NAME memprove_no_lean_runtime
            COMMAND ${CMAKE_COMMAND} -DREADELF=${CMAKE_READELF}
                -DBINARY=$<TARGET_FILE:memprove_certificate_tests>
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/no-lean-runtime.cmake)
    endif()
    if(memprove_lean_available)
        add_test(NAME memprove_initialization_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Initialization.lean)
        add_test(NAME memprove_permission_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Permissions.lean)
        set_tests_properties(memprove_initialization_theorem memprove_permission_theorem
            PROPERTIES WORKING_DIRECTORY ${proof_dir})
    endif()
endif()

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
    src/analysis/dependencies.cpp
    src/analysis/buffer.cpp
    src/analysis/resource.cpp
    src/analysis/aggregate.cpp
    src/analysis/pointer.cpp
    src/analysis/slice.cpp
    src/analysis/array.cpp
    src/analysis/certificate.cpp
    src/analysis/resource_carriers.cpp
    src/analysis/execution.cpp
    src/analysis/sync.cpp
    src/analysis/buffer_lifetime.cpp
    src/analysis/buffer_bounds.cpp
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
    set(native_containers ${CMAKE_CURRENT_SOURCE_DIR}/src/analysis/container_rules.hpp)
    set(generated_containers ${CMAKE_CURRENT_BINARY_DIR}/container_rules.hpp)
    set(native_permissions ${CMAKE_CURRENT_SOURCE_DIR}/src/analysis/permission_rules.hpp)
    set(generated_permissions ${CMAKE_CURRENT_BINARY_DIR}/permission_rules.hpp)
    set(native_execution ${CMAKE_CURRENT_SOURCE_DIR}/src/analysis/execution_rules.hpp)
    set(generated_execution ${CMAKE_CURRENT_BINARY_DIR}/execution_rules.hpp)
    set(native_release ${CMAKE_CURRENT_SOURCE_DIR}/include/analysis/release_rules.hpp)
    set(generated_release ${CMAKE_CURRENT_BINARY_DIR}/release_rules.hpp)
    set(native_buffer_lifetime ${CMAKE_CURRENT_SOURCE_DIR}/src/analysis/buffer_lifetime_rules.hpp)
    set(native_buffer_bounds ${CMAKE_CURRENT_SOURCE_DIR}/src/analysis/buffer_bounds_rules.hpp)
    set(generated_buffer_lifetime ${CMAKE_CURRENT_BINARY_DIR}/buffer_lifetime_rules.hpp)
    set(generated_buffer_bounds ${CMAKE_CURRENT_BINARY_DIR}/buffer_bounds_rules.hpp)
    set(verified_stamp ${CMAKE_CURRENT_BINARY_DIR}/initialization_rules.verified)
    add_custom_command(OUTPUT ${verified_stamp}
        BYPRODUCTS ${generated_rules} ${generated_containers} ${generated_permissions} ${generated_execution} ${generated_release}
            ${generated_buffer_lifetime} ${generated_buffer_bounds}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run Initialization.lean ${generated_rules}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run Containers.lean ${generated_containers}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_containers} ${native_containers}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run Permissions.lean ${generated_permissions}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run Execution.lean ${generated_execution}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run Release.lean ${generated_release}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Identity.lean
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true ManagedIdentity.lean
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run BufferLifetime.lean ${generated_buffer_lifetime}
        COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true --run BufferBounds.lean ${generated_buffer_bounds}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_rules} ${native_rules}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_permissions} ${native_permissions}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_execution} ${native_execution}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_release} ${native_release}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_buffer_lifetime} ${native_buffer_lifetime}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${generated_buffer_bounds} ${native_buffer_bounds}
        COMMAND ${CMAKE_COMMAND} -E touch ${verified_stamp}
        DEPENDS ${proof_dir}/Initialization.lean ${proof_dir}/Permissions.lean ${proof_dir}/Execution.lean
            ${proof_dir}/Containers.lean ${native_containers}
            ${proof_dir}/Release.lean ${proof_dir}/Identity.lean ${proof_dir}/ManagedIdentity.lean
            ${native_rules} ${native_permissions} ${native_execution} ${native_release}
            ${proof_dir}/BufferLifetime.lean ${native_buffer_lifetime}
            ${proof_dir}/BufferBounds.lean ${native_buffer_bounds}
            ${TAIPAN_LEAN_EXECUTABLE}
        WORKING_DIRECTORY ${proof_dir}
        VERBATIM
        COMMENT "Checking Lean memory theorems and native certificate rules")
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
        add_test(NAME memprove_container_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Containers.lean)
        add_test(NAME memprove_permission_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Permissions.lean)
        add_test(NAME memprove_execution_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Execution.lean)
        add_test(NAME memprove_release_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Release.lean)
        add_test(NAME memprove_identity_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true Identity.lean)
        add_test(NAME memprove_managed_identity_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true ManagedIdentity.lean)
        add_test(NAME memprove_buffer_lifetime_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true BufferLifetime.lean)
        add_test(NAME memprove_buffer_bounds_theorem
            COMMAND ${TAIPAN_LEAN_EXECUTABLE} -DwarningAsError=true BufferBounds.lean)
        set_tests_properties(memprove_container_theorem memprove_initialization_theorem memprove_permission_theorem memprove_execution_theorem memprove_release_theorem memprove_identity_theorem memprove_managed_identity_theorem
            memprove_buffer_lifetime_theorem memprove_buffer_bounds_theorem
            PROPERTIES WORKING_DIRECTORY ${proof_dir})
    endif()
endif()

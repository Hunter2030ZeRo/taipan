cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(TaipanFrontend VERSION 0.1.0 LANGUAGES CXX)
    include(CTest)
endif()

if(NOT TARGET ICU::uc)
    find_package(ICU QUIET COMPONENTS uc data)
endif()

add_library(taipan_frontend
    src/diagnostic.cpp
    src/frontend.cpp
    src/semantic/prelude.cpp
    src/foreign.cpp
    src/modules.cpp
    src/syntax/lexer.cpp
    src/syntax/parser.cpp
    src/syntax/format.cpp
    src/semantic/semantic.cpp
    src/semantic/builtins.cpp
    src/semantic/hosted.cpp
    src/semantic/task.cpp
    src/semantic/enum.cpp
    src/semantic/generic.cpp
    src/semantic/comptime.cpp
    src/semantic/comptime_eval.cpp
    src/semantic/comptime_call.cpp
    src/semantic/comptime_enum.cpp
    src/semantic/comptime_vector.cpp
    src/semantic/comptime_storage.cpp
    src/semantic/comptime_scalar.cpp
    src/semantic/comptime_string.cpp
    src/semantic/comptime_layout.cpp
    src/semantic/instantiate.cpp
    src/semantic/pointer.cpp
    src/semantic/integer.cpp
    src/semantic/array.cpp
    src/semantic/declarations.cpp
    src/semantic/buffer.cpp
    src/semantic/lint.cpp
)
# Source modules participate in the normal resolver and dependency trace.
set_property(SOURCE src/modules.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    TAIPAN_STD_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../std")
# The prelude travels with the compiler and LLVM-free frontend consumers.
foreach(module sequence vec)
    set(path "${CMAKE_CURRENT_SOURCE_DIR}/../std/${module}.tp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" source)
    configure_file(src/semantic/prelude.in "${CMAKE_CURRENT_BINARY_DIR}/${module}.inc" @ONLY)
endforeach()
target_include_directories(taipan_frontend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_library(taipan::frontend ALIAS taipan_frontend)
target_compile_features(taipan_frontend PUBLIC cxx_std_23)
if(TARGET ICU::uc)
    set_property(SOURCE src/semantic/comptime_string.cpp APPEND PROPERTY COMPILE_DEFINITIONS TAIPAN_COMPTIME_ICU=1)
    target_link_libraries(taipan_frontend PRIVATE ICU::uc ICU::data)
endif()
set_target_properties(taipan_frontend PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(taipan_frontend PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../std
)

option(TAIPAN_BUILD_FANG "Build the Taipan language server when json-c is available" ON)
if(TAIPAN_BUILD_FANG)
    find_package(json-c CONFIG QUIET)
    if(TARGET json-c::json-c)
        find_package(Threads REQUIRED)
        add_executable(taipan-fang fang/main.cpp fang/document.cpp fang/symbols.cpp fang/workspace.cpp fang/presentation.cpp)
        target_link_libraries(taipan-fang PRIVATE taipan_frontend json-c::json-c Threads::Threads)
    else()
        message(STATUS "json-c not found; taipan-fang unavailable")
    endif()
endif()

add_executable(taipan-tools src/tools-main.cpp)
target_link_libraries(taipan-tools PRIVATE taipan_frontend)

if(MSVC)
    target_compile_options(taipan_frontend PRIVATE /W4 /permissive-)
else()
    target_compile_options(taipan_frontend PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BUILD_TESTING)
    add_executable(taipan_frontend_task_tests tests/task.cpp)
    target_link_libraries(taipan_frontend_task_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_task_pipeline COMMAND taipan_frontend_task_tests)
    add_executable(taipan_frontend_number_parsing_tests tests/number-parsing.cpp)
    target_link_libraries(taipan_frontend_number_parsing_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_number_parsing_pipeline COMMAND taipan_frontend_number_parsing_tests)
    add_executable(taipan_frontend_builtin_tests tests/builtins.cpp)
    target_link_libraries(taipan_frontend_builtin_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_builtin_pipeline COMMAND taipan_frontend_builtin_tests)
    add_executable(taipan_frontend_character_tests tests/character.cpp)
    target_link_libraries(taipan_frontend_character_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_character_pipeline COMMAND taipan_frontend_character_tests)
    add_executable(taipan_frontend_aggregate_tests tests/aggregate.cpp)
    target_link_libraries(taipan_frontend_aggregate_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_aggregate_pipeline COMMAND taipan_frontend_aggregate_tests)
    add_executable(taipan_frontend_resource_tests tests/resource.cpp)
    target_link_libraries(taipan_frontend_resource_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_resource_pipeline COMMAND taipan_frontend_resource_tests)
    add_executable(taipan_frontend_modules_tests tests/modules.cpp)
    target_link_libraries(taipan_frontend_modules_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_modules_pipeline COMMAND taipan_frontend_modules_tests)
    add_executable(taipan_frontend_slice_tests tests/slice.cpp)
    target_link_libraries(taipan_frontend_slice_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_slice_pipeline COMMAND taipan_frontend_slice_tests)
    add_executable(taipan_frontend_array_tests tests/array.cpp)
    target_link_libraries(taipan_frontend_array_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_array_pipeline COMMAND taipan_frontend_array_tests)
    add_executable(taipan_frontend_numbers_tests tests/numbers.cpp)
    target_link_libraries(taipan_frontend_numbers_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_numbers_pipeline COMMAND taipan_frontend_numbers_tests)
    add_executable(taipan_frontend_foreign_tests tests/foreign.cpp)
    target_link_libraries(taipan_frontend_foreign_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_foreign_pipeline COMMAND taipan_frontend_foreign_tests)
    add_executable(taipan_frontend_comptime_tests tests/comptime.cpp)
    target_link_libraries(taipan_frontend_comptime_tests PRIVATE taipan_frontend)
    if(TARGET ICU::uc)
        target_compile_definitions(taipan_frontend_comptime_tests PRIVATE TAIPAN_COMPTIME_ICU=1)
    endif()
    add_test(NAME frontend_comptime_pipeline COMMAND taipan_frontend_comptime_tests)
    add_executable(taipan_frontend_value_generic_tests tests/value-generics.cpp)
    target_link_libraries(taipan_frontend_value_generic_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_value_generic_pipeline COMMAND taipan_frontend_value_generic_tests)
    add_executable(taipan_frontend_generic_tests tests/generic.cpp)
    target_link_libraries(taipan_frontend_generic_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_generic_pipeline COMMAND taipan_frontend_generic_tests)
    add_executable(taipan_frontend_enum_tests tests/enum.cpp)
    target_link_libraries(taipan_frontend_enum_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_enum_pipeline COMMAND taipan_frontend_enum_tests)
    add_executable(taipan_frontend_integer_tests tests/integer.cpp)
    target_link_libraries(taipan_frontend_integer_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_integer_pipeline COMMAND taipan_frontend_integer_tests)
    add_executable(taipan_frontend_comparison_tests tests/comparison.cpp)
    target_link_libraries(taipan_frontend_comparison_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_comparison_pipeline COMMAND taipan_frontend_comparison_tests)
    add_executable(taipan_frontend_values_tests tests/values.cpp)
    target_link_libraries(taipan_frontend_values_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_values_pipeline COMMAND taipan_frontend_values_tests)
    add_executable(taipan_frontend_auto_tests tests/auto.cpp)
    target_link_libraries(taipan_frontend_auto_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_auto_pipeline COMMAND taipan_frontend_auto_tests)
    add_executable(taipan_frontend_tools_tests tests/tools.cpp)
    target_link_libraries(taipan_frontend_tools_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_tools_pipeline COMMAND taipan_frontend_tools_tests)
    add_executable(taipan_frontend_buffer_tests tests/buffer.cpp)
    target_link_libraries(taipan_frontend_buffer_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_buffer_pipeline COMMAND taipan_frontend_buffer_tests)
    add_executable(taipan_frontend_struct_tests tests/struct.cpp)
    target_link_libraries(taipan_frontend_struct_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_struct_pipeline COMMAND taipan_frontend_struct_tests)
    add_executable(taipan_frontend_tests tests/frontend.cpp)
    target_link_libraries(taipan_frontend_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_pipeline COMMAND taipan_frontend_tests)
    add_test(NAME frontend_consumer COMMAND ${CMAKE_COMMAND}
        -DFRONTEND_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}
        -DCONSUMER_BINARY=${CMAKE_CURRENT_BINARY_DIR}/consumer-build
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer.cmake)
endif()

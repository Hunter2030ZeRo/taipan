cmake_minimum_required(VERSION 3.25)

project(
    Taipan
    VERSION 0.1.0
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TAIPAN_BUILD_COMPILER "Build taipanc and the LLVM/LLD compiler core" ON)
option(TAIPAN_BUILD_HISS "Build the Go Hiss toolchain driver when Go is available" ON)

include(CTest)
add_subdirectory(frontend)
add_subdirectory(tir)
add_subdirectory(libmemprove)
find_package(ICU REQUIRED COMPONENTS uc data)
add_subdirectory(runtime)

if(TAIPAN_BUILD_COMPILER)
    add_subdirectory(interop)
    add_subdirectory(backend)
    add_subdirectory(compiler)
endif()
if(TAIPAN_BUILD_HISS)
    add_subdirectory(hiss)
endif()

if(BUILD_TESTING AND TAIPAN_BUILD_COMPILER)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_READELF)
        add_test(NAME taipanc_no_lean_runtime
            COMMAND ${CMAKE_COMMAND} -DREADELF=${CMAKE_READELF}
                -DBINARY=$<TARGET_FILE:taipanc>
                -P ${CMAKE_CURRENT_SOURCE_DIR}/libmemprove/tests/no-lean-runtime.cmake)
    endif()
    add_executable(taipan_raii_tests tests/raii.cpp)
    target_link_libraries(taipan_raii_tests PRIVATE taipan_core)
    add_test(NAME raii_pipeline COMMAND taipan_raii_tests)
    add_executable(taipan_parallel_tests tests/parallel.cpp)
    target_link_libraries(taipan_parallel_tests PRIVATE taipan_core)
    add_test(NAME parallel_pipeline COMMAND taipan_parallel_tests)
    add_executable(taipan_aggregate_tests tests/aggregate.cpp)
    target_link_libraries(taipan_aggregate_tests PRIVATE taipan_core)
    add_test(NAME aggregate_pipeline COMMAND taipan_aggregate_tests)
    add_executable(taipan_copy_tests tests/copy.cpp)
    target_link_libraries(taipan_copy_tests PRIVATE taipan_core)
    add_test(NAME copy_pipeline COMMAND taipan_copy_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-copy.tp)
    add_executable(taipan_slice_tests tests/slice.cpp)
    target_link_libraries(taipan_slice_tests PRIVATE taipan_core)
    add_test(NAME slice_pipeline COMMAND taipan_slice_tests)
    if(TAIPAN_NATIVE_ELF_LINK AND TARGET hiss)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_test(NAME cross_targets_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/cross-targets.py
            $<TARGET_FILE:taipanc> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME executor_runtime_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/executor-runtime.py
            ${TAIPAN_INTEROP_CLANG} ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_executor_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-executor.py
            $<TARGET_FILE:taipanc> ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(executor_runtime_pipeline native_executor_pipeline PROPERTIES TIMEOUT 120)
        add_test(NAME task_runtime_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/task-runtime.py
            ${TAIPAN_INTEROP_CLANG} ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_number_parsing_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-number-parsing.py
            $<TARGET_FILE:taipanc> ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_builtins_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-builtins.py
            $<TARGET_FILE:taipanc> $<TARGET_FILE:taipan-tools> ${TAIPAN_INTEROP_CLANG}
            $<TARGET_FILE:taipan_runtime> ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_raii_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-raii.py
            $<TARGET_FILE:taipanc> ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_aggregate_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-aggregate.py
            $<TARGET_FILE:taipanc> $<TARGET_FILE:taipan-tools> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss
            ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_collections_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-collections.py
            $<TARGET_FILE:taipanc> ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
        add_test(NAME native_loans_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-loans.py
            $<TARGET_FILE:taipanc> ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
        add_test(NAME native_resource_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-resource.py
            $<TARGET_FILE:taipanc> $<TARGET_FILE:taipan-tools> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss
            ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_modules_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-modules.py
            $<TARGET_FILE:taipanc> $<TARGET_FILE:taipan-tools> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss
            ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_incremental_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-incremental.py
            $<TARGET_FILE:taipanc> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_parallel_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-parallel.py
            $<TARGET_FILE:taipanc> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss
            $<TARGET_FILE:taipan-tools> ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_character_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-character.py
            $<TARGET_FILE:taipanc> $<TARGET_FILE:taipan-tools> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss
            ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_numbers_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-numbers.py
            $<TARGET_FILE:taipanc> ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime> ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME native_interop_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-interop.py
            $<TARGET_FILE:taipanc> $<TARGET_FILE:taipan-tools> ${CMAKE_CURRENT_BINARY_DIR}/hiss/hiss
            ${TAIPAN_INTEROP_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/interop ${CMAKE_CURRENT_BINARY_DIR})
    endif()
    add_executable(taipan_generic_tests tests/generic.cpp)
    target_link_libraries(taipan_generic_tests PRIVATE taipan_core)
    add_test(NAME generic_pipeline COMMAND taipan_generic_tests)
    add_executable(taipan_buffer_tests tests/buffer.cpp)
    target_link_libraries(taipan_buffer_tests PRIVATE taipan_core)
    add_test(NAME buffer_pipeline COMMAND taipan_buffer_tests)
    add_executable(taipan_struct_tests tests/struct.cpp)
    target_link_libraries(taipan_struct_tests PRIVATE taipan_core)
    add_test(NAME struct_pipeline COMMAND taipan_struct_tests)
    add_executable(taipan_range_tests tests/range.cpp)
    target_link_libraries(taipan_range_tests PRIVATE taipan_core)
    add_test(NAME range_pipeline COMMAND taipan_range_tests)
    add_executable(taipan_loop_tests tests/loop.cpp)
    target_link_libraries(taipan_loop_tests PRIVATE taipan_core)
    add_test(NAME loop_pipeline COMMAND taipan_loop_tests)
    add_executable(taipan_logic_tests tests/logic.cpp)
    target_link_libraries(taipan_logic_tests PRIVATE taipan_core)
    add_test(NAME logic_pipeline COMMAND taipan_logic_tests)
    add_executable(taipan_binding_tests tests/bindings.cpp)
    target_link_libraries(taipan_binding_tests PRIVATE taipan_core)
    add_test(NAME binding_pipeline COMMAND taipan_binding_tests)
    add_executable(taipan_scalar_tests tests/scalar.cpp)
    target_link_libraries(taipan_scalar_tests PRIVATE taipan_core)
    add_test(NAME scalar_pipeline COMMAND taipan_scalar_tests)
    find_program(TAIPAN_CLANG clang REQUIRED)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME native_copy_pipeline COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-copy.py
        $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    add_test(NAME native_slice_pipeline COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-slice.py
        $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    add_test(NAME native_vector_pipeline COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-vector.py
        $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    foreach(module IN ITEMS path text-io random-time bits buffer-bounds core-ptr core-mem alloc sync containers)
        string(REPLACE "-" "_" test_name "${module}")
        add_test(NAME native_${test_name}_pipeline COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-${module}.py
            $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    endforeach()
    add_test(NAME native_math_pipeline COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-math.py
        $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    add_test(NAME native_string_methods_pipeline COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-string-methods.py
        $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    add_test(NAME native_array_pipeline COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-array.py
        $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    add_test(NAME native_comptime_pipeline COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-comptime.py
        $<TARGET_FILE:taipanc> ${TAIPAN_CLANG} $<TARGET_FILE:taipan_runtime>
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${TAIPAN_NATIVE_ELF_LINK})
    add_test(NAME native_generic_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DRUNTIME_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/src
        -DRUNTIME_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
        -DFRONTEND_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/frontend/include
        -DICU_UC=${ICU_UC_LIBRARIES}
        -DICU_DATA=${ICU_DATA_LIBRARIES}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-generic.cmake)
    add_test(NAME native_enum_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DRUNTIME_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/src
        -DRUNTIME_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
        -DFRONTEND_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/frontend/include
        -DICU_UC=${ICU_UC_LIBRARIES}
        -DICU_DATA=${ICU_DATA_LIBRARIES}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-enum.cmake)
    add_test(NAME native_integer_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DRUNTIME_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/src
        -DRUNTIME_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
        -DFRONTEND_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/frontend/include
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-integer.cmake)
    add_test(NAME native_comparison_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-comparison.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DICU_UC=${ICU_UC_LIBRARIES}
        -DICU_DATA=${ICU_DATA_LIBRARIES}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-comparison.cmake)
    add_test(NAME native_values_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-values.tp
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DRUNTIME_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/src
        -DRUNTIME_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
        -DFRONTEND_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/frontend/include
        -DICU_UC=${ICU_UC_LIBRARIES}
        -DICU_DATA=${ICU_DATA_LIBRARIES}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-values.cmake)
    add_test(NAME native_auto_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-auto.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-auto.cmake)
    add_test(NAME native_buffer_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DRUNTIME_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/src
        -DRUNTIME_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
        -DFRONTEND_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/frontend/include
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-buffer.cmake)
    add_test(NAME native_struct_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-struct.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-struct.cmake)
    add_test(NAME native_range_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-range.cmake)
    add_test(NAME native_loop_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-loop.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-loop.cmake)
    add_test(NAME native_logic_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-logic.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-logic.cmake)
    add_test(NAME native_binding_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-bindings.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-bindings.cmake)
    add_test(NAME native_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-scalar.tp
        -DPRINT_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-print.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native.cmake)
    add_executable(taipan_branch_tests tests/branch.cpp)
    target_link_libraries(taipan_branch_tests PRIVATE taipan_core)
    add_test(NAME branch_pipeline COMMAND taipan_branch_tests)
    add_test(NAME native_branch_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCORE_TEST=$<TARGET_FILE:taipan_branch_tests>
        -DPHI_DRIVER=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-branch-phi.c
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-branch.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-branch.cmake)
    add_executable(taipan_none_tests tests/none.cpp)
    target_link_libraries(taipan_none_tests PRIVATE taipan_core)
    add_test(NAME none_pipeline COMMAND taipan_none_tests)
    add_test(NAME native_none_pipeline COMMAND ${CMAKE_COMMAND}
        -DCOMPILER=$<TARGET_FILE:taipanc>
        -DCLANG=${TAIPAN_CLANG}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/native-none.tp
        -DRUNTIME=$<TARGET_FILE:taipan_runtime>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}
        -DEMBEDDED_LINK=${TAIPAN_NATIVE_ELF_LINK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-none.cmake)
endif()

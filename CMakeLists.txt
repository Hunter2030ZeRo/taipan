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

include(CTest)
add_subdirectory(frontend)
add_subdirectory(runtime)

if(TAIPAN_BUILD_COMPILER)
    add_subdirectory(compiler)
endif()

if(BUILD_TESTING AND TAIPAN_BUILD_COMPILER)
    add_executable(taipan_scalar_tests tests/scalar.cpp)
    target_link_libraries(taipan_scalar_tests PRIVATE taipan_core)
    add_test(NAME scalar_pipeline COMMAND taipan_scalar_tests)
    find_program(TAIPAN_CLANG clang REQUIRED)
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

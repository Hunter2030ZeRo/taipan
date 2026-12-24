find_package(LLVM REQUIRED CONFIG)
find_package(LLD REQUIRED CONFIG)

message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION}")
message(STATUS "LLVMConfig.cmake: ${LLVM_DIR}")

add_library(taipan_core
    src/driver/driver.cpp
    src/driver/stages.cpp
    src/driver/ownership_cache.cpp
    src/driver/verify.cpp
    src/driver/memory_report.cpp
    src/driver/linker.cpp
)

# Solver support is optional and never linked into generated programs.
find_package(Z3 CONFIG QUIET)
if(TARGET z3::libz3)
    set(TAIPAN_HAS_Z3 TRUE PARENT_SCOPE)
    target_link_libraries(taipan_core PRIVATE z3::libz3)
    target_compile_definitions(taipan_core PRIVATE TAIPAN_HAS_Z3)
endif()

add_executable(taipanc src/main.cpp)
target_include_directories(taipan_core SYSTEM PRIVATE
    ${LLD_INCLUDE_DIRS}
)
target_include_directories(taipan_core PRIVATE
    ${PROJECT_SOURCE_DIR}/runtime/include
)

target_link_libraries(taipan_core PRIVATE
    lldELF
    lldCommon
)
find_package(Threads REQUIRED)
target_link_libraries(taipan_core PUBLIC taipan_frontend taipan_imports taipan_backend memprove PRIVATE Threads::Threads)
target_compile_definitions(taipan_core PRIVATE
    TAIPAN_RUNTIME_LIB="$<TARGET_FILE:taipan_runtime>"
    TAIPAN_ICU_UC_LIB="${ICU_UC_LIBRARIES}"
    TAIPAN_ICU_DATA_LIB="${ICU_DATA_LIBRARIES}"
)
add_dependencies(taipan_core taipan_runtime)
target_link_libraries(taipanc PRIVATE taipan_core)
if(TARGET LLVM)
    target_link_libraries(taipan_core PRIVATE LLVM)
else()
    llvm_map_components_to_libnames(TAIPAN_LLVM_LIBS Core Support BitReader BitWriter Analysis Passes TransformUtils Linker nativecodegen)
    target_link_libraries(taipan_core PRIVATE ${TAIPAN_LLVM_LIBS})
endif()
target_include_directories(taipan_core SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})

# Resolve the local GNU-compatible C runtime at configure time.
set(TAIPAN_NATIVE_ELF_LINK FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64"
        AND NOT CMAKE_CROSSCOMPILING)
    set(TAIPAN_NATIVE_ELF_LINK TRUE)
    set(runtime_files
        "SCRT1|Scrt1.o" "CRTI|crti.o" "CRTBEGIN|crtbeginS.o"
        "CRTEND|crtendS.o" "CRTN|crtn.o" "LIBGCC|libgcc.a"
        "LIBC|libc.so" "DYNAMIC_LINKER|ld-linux-x86-64.so.2")
    foreach(entry IN LISTS runtime_files)
        string(REPLACE "|" ";" fields "${entry}")
        list(GET fields 0 key)
        list(GET fields 1 filename)
        execute_process(COMMAND "${CMAKE_C_COMPILER}" "-print-file-name=${filename}"
            RESULT_VARIABLE status OUTPUT_VARIABLE path ERROR_VARIABLE errors
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT status EQUAL 0 OR NOT IS_ABSOLUTE "${path}" OR NOT EXISTS "${path}")
            message(STATUS "Native ELF linking unavailable: cannot locate ${filename}")
            set(TAIPAN_NATIVE_ELF_LINK FALSE)
            break()
        endif()
        file(REAL_PATH "${path}" path)
        set(TAIPAN_HOST_${key} "${path}")
    endforeach()
    if(TAIPAN_NATIVE_ELF_LINK)
        foreach(entry IN ITEMS "LIBC_SHARED|libc.so.6" "LIBC_NONSHARED|libc_nonshared.a"
                "LIBGCC_SHARED|libgcc_s.so.1" "LIBGCC_SCRIPT|libgcc_s.so")
            string(REPLACE "|" ";" fields "${entry}")
            list(GET fields 0 key)
            list(GET fields 1 filename)
            execute_process(COMMAND "${CMAKE_C_COMPILER}" "-print-file-name=${filename}"
                RESULT_VARIABLE status OUTPUT_VARIABLE path OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(status EQUAL 0 AND IS_ABSOLUTE "${path}" AND EXISTS "${path}")
                file(REAL_PATH "${path}" path)
                target_compile_definitions(taipan_core PRIVATE "TAIPAN_HOST_${key}=\"${path}\"")
            endif()
        endforeach()
        target_compile_definitions(taipan_core PRIVATE TAIPAN_NATIVE_ELF_LINK)
        foreach(entry IN ITEMS "LIBSTDCXX|libstdc++.so" "LIBM|libm.so.6")
            string(REPLACE "|" ";" fields "${entry}")
            list(GET fields 0 key)
            list(GET fields 1 filename)
            execute_process(COMMAND "${CMAKE_CXX_COMPILER}" "-print-file-name=${filename}"
                RESULT_VARIABLE status OUTPUT_VARIABLE path OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(status EQUAL 0 AND IS_ABSOLUTE "${path}" AND EXISTS "${path}")
                file(REAL_PATH "${path}" path)
                target_compile_definitions(taipan_core PRIVATE "TAIPAN_HOST_${key}=\"${path}\"")
            endif()
        endforeach()
        foreach(entry IN LISTS runtime_files)
            string(REPLACE "|" ";" fields "${entry}")
            list(GET fields 0 key)
            target_compile_definitions(taipan_core PRIVATE
                "TAIPAN_HOST_${key}=\"${TAIPAN_HOST_${key}}\"")
        endforeach()
    endif()
endif()
set(TAIPAN_NATIVE_ELF_LINK "${TAIPAN_NATIVE_ELF_LINK}" PARENT_SCOPE)

# Cross executables use the Linux syscall ABI directly. Compile the matching
# provider once, without target libc headers, a sysroot or a cross GCC.
if(TAIPAN_NATIVE_ELF_LINK)
    execute_process(COMMAND "${TAIPAN_INTEROP_CLANG}" --print-targets
        OUTPUT_VARIABLE clang_targets)
    function(taipan_linux_target arch llvm_arch)
        if(NOT "${llvm_arch}" IN_LIST LLVM_TARGETS_TO_BUILD
                OR NOT clang_targets MATCHES "[ \t]${arch}[ \t]+-")
            return()
        endif()
        set(provider "${CMAKE_CURRENT_BINARY_DIR}/taipan-${arch}-linux-gnu.o")
        add_custom_command(OUTPUT "${provider}"
            COMMAND "${TAIPAN_INTEROP_CLANG}" --target=${arch}-linux-gnu ${ARGN}
                -std=c11 -O2 -ffreestanding -fno-builtin -fno-stack-protector
                -ffunction-sections -fdata-sections -nostdlibinc
                -I${PROJECT_SOURCE_DIR}/frontend/include -I${PROJECT_SOURCE_DIR}/runtime/include
                -MD -MF "${provider}.d" -c "${PROJECT_SOURCE_DIR}/runtime/src/cross/linux.c" -o "${provider}"
            DEPENDS "${PROJECT_SOURCE_DIR}/runtime/src/cross/linux.c" "${TAIPAN_INTEROP_CLANG}"
            DEPFILE "${provider}.d" VERBATIM)
        add_custom_target(taipan_linux_${arch} DEPENDS "${provider}")
        add_dependencies(taipan_core taipan_linux_${arch})
        string(TOUPPER "${arch}" upper)
        target_compile_definitions(taipan_core PRIVATE TAIPAN_CROSS_${upper}="${provider}")
        target_compile_definitions(taipan_backend PRIVATE TAIPAN_CROSS_${upper})
        if(NOT TARGET LLVM)
            llvm_map_components_to_libnames(cross_libs ${llvm_arch})
            target_link_libraries(taipan_backend PRIVATE ${cross_libs})
        endif()
    endfunction()
    taipan_linux_target(aarch64 AArch64)
    taipan_linux_target(riscv64 RISCV -march=rv64gc -mabi=lp64d -mno-relax)
endif()

target_include_directories(
    taipan_core
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_options(
        taipan_core PRIVATE
        /W4
        /permissive-
    )
else()
    target_compile_options(
        taipan_core PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

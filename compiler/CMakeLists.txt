find_package(LLVM REQUIRED CONFIG)
find_package(LLD REQUIRED CONFIG)

message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION}")
message(STATUS "LLVMConfig.cmake: ${LLVM_DIR}")

add_library(taipan_core

    src/ir/tir.cpp
    src/analysis/memory.cpp
    src/backend/llvm/llvm.cpp
    src/driver/driver.cpp
    src/driver/linker.cpp
)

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
target_link_libraries(taipan_core PUBLIC taipan_frontend)
target_compile_definitions(taipan_core PRIVATE
    TAIPAN_RUNTIME_LIB="$<TARGET_FILE:taipan_runtime>"
)
add_dependencies(taipan_core taipan_runtime)
target_link_libraries(taipanc PRIVATE taipan_core)
if(TARGET LLVM)
    target_link_libraries(taipan_core PRIVATE LLVM)
else()
    llvm_map_components_to_libnames(TAIPAN_LLVM_LIBS Core Support nativecodegen)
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
        target_compile_definitions(taipan_core PRIVATE TAIPAN_NATIVE_ELF_LINK)
        foreach(entry IN LISTS runtime_files)
            string(REPLACE "|" ";" fields "${entry}")
            list(GET fields 0 key)
            target_compile_definitions(taipan_core PRIVATE
                "TAIPAN_HOST_${key}=\"${TAIPAN_HOST_${key}}\"")
        endforeach()
    endif()
endif()
set(TAIPAN_NATIVE_ELF_LINK "${TAIPAN_NATIVE_ELF_LINK}" PARENT_SCOPE)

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

find_program(TAIPAN_GO go)
if(NOT TAIPAN_GO)
    message(STATUS "Go not found; Hiss target unavailable")
    return()
endif()
set(HISS_EXECUTABLE "${CMAKE_CURRENT_BINARY_DIR}/hiss")
add_custom_target(hiss ALL
    COMMAND ${CMAKE_COMMAND} -E env GOCACHE=${CMAKE_CURRENT_BINARY_DIR}/go-cache
        ${TAIPAN_GO} build -buildvcs=false -o ${HISS_EXECUTABLE} ./cmd/hiss
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    VERBATIM)
if(TARGET taipan-fang)
    add_dependencies(hiss taipan-fang)
endif()
if(BUILD_TESTING)
    add_test(NAME hiss_unit COMMAND ${CMAKE_COMMAND} -E env GOCACHE=${CMAKE_CURRENT_BINARY_DIR}/go-cache
        ${TAIPAN_GO} test ./...)
    set_tests_properties(hiss_unit PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    if(TARGET taipan-fang)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME hiss_lsp COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/lsp.py ${HISS_EXECUTABLE} $<TARGET_FILE:taipan-fang>)
            set_tests_properties(hiss_lsp PROPERTIES TIMEOUT 30)
        endif()
    endif()
    if(TARGET taipanc AND TAIPAN_NATIVE_ELF_LINK)
        add_test(NAME hiss_native COMMAND ${CMAKE_COMMAND}
            -DHAS_Z3=${TAIPAN_HAS_Z3}
            -DHISS=${HISS_EXECUTABLE}
            -DCOMPILER=$<TARGET_FILE:taipanc>
            -DTOOLS=$<TARGET_FILE:taipan-tools>
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/native
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/native.cmake)
    endif()
endif()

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
if(BUILD_TESTING)
    add_test(NAME hiss_unit COMMAND ${CMAKE_COMMAND} -E env GOCACHE=${CMAKE_CURRENT_BINARY_DIR}/go-cache
        ${TAIPAN_GO} test ./...)
    set_tests_properties(hiss_unit PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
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

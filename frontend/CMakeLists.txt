cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(TaipanFrontend VERSION 0.1.0 LANGUAGES CXX)
    include(CTest)
endif()

add_library(taipan_frontend
    src/frontend.cpp
    src/syntax/lexer.cpp
    src/syntax/parser.cpp
    src/semantic/semantic.cpp
)
add_library(taipan::frontend ALIAS taipan_frontend)
target_compile_features(taipan_frontend PUBLIC cxx_std_23)
set_target_properties(taipan_frontend PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(taipan_frontend PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(taipan_frontend PRIVATE /W4 /permissive-)
else()
    target_compile_options(taipan_frontend PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BUILD_TESTING)
    add_executable(taipan_frontend_tests tests/frontend.cpp)
    target_link_libraries(taipan_frontend_tests PRIVATE taipan_frontend)
    add_test(NAME frontend_pipeline COMMAND taipan_frontend_tests)
    add_test(NAME frontend_consumer COMMAND ${CMAKE_COMMAND}
        -DFRONTEND_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}
        -DCONSUMER_BINARY=${CMAKE_CURRENT_BINARY_DIR}/consumer-build
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer.cmake)
endif()

add_library(taipan_runtime STATIC
    src/io.c
)
set_target_properties(taipan_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(taipan_runtime
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

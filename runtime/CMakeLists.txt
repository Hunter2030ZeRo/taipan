add_library(taipan_runtime STATIC
    src/executor.c
    src/sync.c
    src/timer.c
    src/time.c
    src/random.c
    src/file_system.c
    src/streams.c
    src/path.c
    src/task.c
    src/builtins.c
    src/statistics.c
    src/statistics_median.c
    src/statistics_stdev.c
    src/parse_numbers.c
    src/parse_float.c
    src/character.c
    src/io.c
    src/memory.c
    src/alloc.c
    src/vector.c
    src/collections.c
    src/test.c
    src/property.c
    src/strings.c
    src/format_float.c
    src/strings_unicode.c
    src/strings_split.c
    src/integer.c
    src/array.c
    src/slice.c
)
set_target_properties(taipan_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(taipan_runtime
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(taipan_runtime PRIVATE ${PROJECT_SOURCE_DIR}/frontend/include)
find_package(Threads REQUIRED)
target_link_libraries(taipan_runtime PUBLIC ICU::uc ICU::data Threads::Threads)
if(UNIX)
    target_link_libraries(taipan_runtime PUBLIC m)
endif()

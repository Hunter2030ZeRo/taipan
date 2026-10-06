execute_process(COMMAND "${CMAKE_COMMAND}"
    -S "${FRONTEND_SOURCE}/tests/consumer" -B "${CONSUMER_BINARY}"
    -DTAIPAN_FRONTEND_SOURCE=${FRONTEND_SOURCE}
    -DCMAKE_DISABLE_FIND_PACKAGE_LLVM=ON -DCMAKE_DISABLE_FIND_PACKAGE_LLD=ON
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "frontend consumer configure failed: ${output}${errors}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${CONSUMER_BINARY}" --config Debug --verbose
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "frontend consumer build failed: ${output}${errors}")
endif()
if("${output}${errors}" MATCHES "(-lLLVM|-llld|libLLVM|liblld|compiler/src)")
    message(FATAL_ERROR "frontend consumer inherited compiler dependencies: ${output}${errors}")
endif()
execute_process(COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${CONSUMER_BINARY}"
    -C Debug --output-on-failure RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "frontend consumer failed: ${output}${errors}")
endif()

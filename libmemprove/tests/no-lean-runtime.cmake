execute_process(COMMAND "${READELF}" -d "${BINARY}"
    RESULT_VARIABLE status OUTPUT_VARIABLE dependencies ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "Cannot inspect ${BINARY}: ${error}")
endif()
if(dependencies MATCHES "NEEDED[^\n]*(libmemprove_lean|liblean)")
    message(FATAL_ERROR "Native compiler code depends on the Lean runtime")
endif()

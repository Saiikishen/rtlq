find_package(Python 3.9 REQUIRED COMPONENTS Interpreter)
set(cli_suites hierarchy)
if(RTLQ_ANALOG_ONLY)
    set(RTLQ_TEST_FRONTEND "" CACHE FILEPATH "Optional Phase 2+ RTLQ binary for SystemVerilog integration tests")
    set(frontend "${RTLQ_TEST_FRONTEND}")
else()
    set(frontend "$<TARGET_FILE:rtlq>")
    list(APPEND cli_suites graph circuit)
    foreach(suite IN ITEMS base revised compare state controls diagnostics)
        add_test(NAME rtlq.${suite}
            COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check.py"
                    "$<TARGET_FILE:rtlq>" "${suite}")
        set_tests_properties(rtlq.${suite} PROPERTIES
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 45)
    endforeach()
endif()
foreach(suite IN ITEMS dc waves)
    add_test(NAME rtlq.${suite}
        COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_${suite}.py"
                "$<TARGET_FILE:rtlq>" "${frontend}")
    set_tests_properties(rtlq.${suite} PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 90)
endforeach()
foreach(suite IN LISTS cli_suites)
    add_test(NAME rtlq.${suite}
        COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_${suite}.py"
                "$<TARGET_FILE:rtlq>")
    set_tests_properties(rtlq.${suite} PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 90)
endforeach()

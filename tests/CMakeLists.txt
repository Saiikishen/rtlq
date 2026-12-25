find_package(Python 3.9 REQUIRED COMPONENTS Interpreter)
foreach(suite IN ITEMS base revised compare state controls diagnostics)
    add_test(NAME rtlq.${suite}
        COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check.py"
                "$<TARGET_FILE:rtlq>" "${suite}")
    set_tests_properties(rtlq.${suite} PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 45)
endforeach()
foreach(suite IN ITEMS graph circuit)
    add_test(NAME rtlq.${suite}
        COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_${suite}.py"
                "$<TARGET_FILE:rtlq>")
    set_tests_properties(rtlq.${suite} PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 90)
endforeach()

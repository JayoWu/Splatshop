# A model path opts this build directory into isolated GPU acceptance tests.
# Normal editor builds have no inbox, automated approvals or row readback.
set(SPLATSHOP_TRUCK_MODEL "" CACHE FILEPATH "Truck iteration_30000 PLY for the test-only editor")
if(NOT SPLATSHOP_TRUCK_MODEL)
    return()
endif()
if(NOT TARGET assistant_task_panel OR NOT SPLATSHOP_ENABLE_MCP)
    message(FATAL_ERROR "Truck tests need Windows, editor tests, Python 3.10+, AI Assistant and MCP.")
endif()
if(NOT EXISTS "${SPLATSHOP_TRUCK_MODEL}")
    message(FATAL_ERROR "Truck PLY does not exist: ${SPLATSHOP_TRUCK_MODEL}")
endif()

set_property(TARGET ${TARGET_NAME} PROPERTY OUTPUT_NAME SplatEditorParity)
target_sources(${TARGET_NAME} PRIVATE tests/editor/SelectionHarness.cpp)
set_property(SOURCE src/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS SPLATSHOP_SELECTION_TEST_HOST=1)
set_property(TARGET assistant_task_panel PROPERTY EXCLUDE_FROM_ALL FALSE)
foreach(_test truck_parity truck_sdk truck_skills truck_lab truck_render)
    add_test(NAME ${_test} COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/editor/${_test}.py" "${SPLATSHOP_TRUCK_MODEL}")
    set_tests_properties(${_test} PROPERTIES LABELS truck TIMEOUT 420 RUN_SERIAL TRUE
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        ENVIRONMENT "SPLATSHOP_EXECUTABLE=$<TARGET_FILE:${TARGET_NAME}>;SPLATSHOP_SKILL_TEST_HOST=$<TARGET_FILE:assistant_skill_session>;SPLATSHOP_PANEL_TEST_HOST=$<TARGET_FILE:assistant_task_panel>;SPLATSHOP_PARITY_DIR=;PYTHONIOENCODING=utf-8")
endforeach()
add_custom_target(check_truck
    COMMAND "${CMAKE_CTEST_COMMAND}" -C $<CONFIG> -L truck --output-on-failure
    DEPENDS ${TARGET_NAME} assistant_skill_session assistant_task_panel
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}" USES_TERMINAL VERBATIM)

# Protocol-independent catalog, jobs and native operations. Only the editor
# executable owns the render-thread handlers that touch SplatEditor.
option(SPLATSHOP_BUILD_MCP_TESTS "Build MCP protocol and loopback tests" OFF)
option(SPLATSHOP_BUILD_EDITOR_TESTS "Build Editor API, SDK and assistant tests" ${SPLATSHOP_BUILD_MCP_TESTS})
add_library(splatshop_editor_api STATIC src/editor/EditorApi.cpp src/editor/Jobs.cpp)
target_include_directories(splatshop_editor_api PUBLIC src libs)
add_library(splatshop_codec STATIC src/codec/Messages.cpp)
target_link_libraries(splatshop_codec PUBLIC splatshop_editor_api)
target_link_libraries(${TARGET_NAME} splatshop_codec)
target_sources(${TARGET_NAME} PRIVATE
    src/editor/EditorRuntime.cpp src/editor/Transaction.cpp
    src/editor/selection/SelectionEdit.cpp src/editor/operations/ExperimentTools.cpp
    src/editor/queries/DepthPick.cpp src/editor/queries/SelectionEvidence.cpp
    src/editor/queries/InversphereFit.cpp src/editor/queries/SceneState.cpp
    src/editor/operations/EditorTools.cpp src/editor/operations/EditTools.cpp
    src/editor/operations/ProxyTools.cpp src/editor/operations/SelectorTools.cpp
    src/editor/operations/ProjectTools.cpp src/editor/operations/SelectionTools.cpp
    src/editor/operations/CameraTools.cpp src/editor/operations/HybridTools.cpp
    src/editor/operations/RenderTools.cpp)

if(SPLATSHOP_BUILD_EDITOR_TESTS)
    enable_testing()
    add_executable(editor_job_tests tests/editor/jobs.cpp)
    target_link_libraries(editor_job_tests PRIVATE splatshop_editor_api)
    add_test(NAME editor_jobs COMMAND editor_job_tests)
    add_executable(editor_selection_tests tests/editor/selection_rules.cpp)
    target_include_directories(editor_selection_tests PRIVATE src)
    add_test(NAME editor_selection_rules COMMAND editor_selection_tests)
    add_executable(render_backend_tests tests/architecture/render_backends.cpp)
    target_include_directories(render_backend_tests PRIVATE src)
    if(SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR)
        target_compile_definitions(render_backend_tests PRIVATE SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR=1)
    endif()
    add_test(NAME render_backends COMMAND render_backend_tests)

    add_executable(sphere_inversion_tests tests/architecture/sphere_inversion.cpp)
    target_include_directories(sphere_inversion_tests PRIVATE src)
    add_test(NAME sphere_inversion COMMAND sphere_inversion_tests)

    add_executable(inversphere_fit_tests tests/architecture/inversphere_fit.cpp)
    target_include_directories(inversphere_fit_tests PRIVATE src)
    add_test(NAME inversphere_fit COMMAND inversphere_fit_tests)
    find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        foreach(_case contract providers)
            add_test(NAME architecture_${_case} COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/architecture/test_${_case}.py")
            set_tests_properties(architecture_${_case} PROPERTIES TIMEOUT 90)
        endforeach()
        add_test(NAME editor_python_sdk COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/editor/test_sdk.py")
        set_tests_properties(editor_python_sdk PROPERTIES TIMEOUT 40)
        foreach(_case vision agent depth skills lab)
            add_test(NAME editor_${_case} COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/editor/test_${_case}.py")
            set_tests_properties(editor_${_case} PROPERTIES TIMEOUT 40)
        endforeach()
    endif()
endif()

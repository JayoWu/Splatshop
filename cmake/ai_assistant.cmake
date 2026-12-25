option(SPLATSHOP_ENABLE_AI_ASSISTANT "Enable the Windows AI Assistant panel" ON)
if(WIN32 AND SPLATSHOP_ENABLE_AI_ASSISTANT)
    add_library(splatshop_assistant STATIC src/ai_assistant/Session.cpp
        src/ai_assistant/SkillSession.cpp src/ai_assistant/Runner.cpp src/ai_assistant/TaskMonitor.cpp)
    target_link_libraries(splatshop_assistant PUBLIC splatshop_codec)
    target_sources(${TARGET_NAME} PRIVATE src/ai_assistant/Assistant.cpp src/ai_assistant/TaskPanel.cpp)
    target_link_libraries(${TARGET_NAME} splatshop_assistant Crypt32)
    set_property(SOURCE src/main.cpp src/SplatEditor.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS SPLATSHOP_ENABLE_AI_ASSISTANT=1)
endif()
if(SPLATSHOP_BUILD_EDITOR_TESTS AND SPLATSHOP_ENABLE_AI_ASSISTANT)
    add_executable(assistant_prompt_tests tests/ai_assistant/prompt.cpp
        libs/imgui/imgui.cpp libs/imgui/imgui_draw.cpp libs/imgui/imgui_widgets.cpp libs/imgui/imgui_tables.cpp)
    target_include_directories(assistant_prompt_tests PRIVATE src libs/imgui)
    add_test(NAME assistant_prompt COMMAND assistant_prompt_tests)
    find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME assistant_providers COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/ai_assistant/test_providers.py")
        if(TARGET splatshop_assistant)
            add_executable(assistant_tests tests/ai_assistant/session.cpp)
            if(MSVC)
                target_compile_options(assistant_tests PRIVATE /utf-8)
            endif()
            target_link_libraries(assistant_tests PRIVATE splatshop_assistant)
            add_test(NAME assistant_session COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/ai_assistant/loopback.py" "$<TARGET_FILE:assistant_tests>")
            set_tests_properties(assistant_session PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 40)
            add_executable(assistant_skill_session tests/ai_assistant/skill_session.cpp)
            target_link_libraries(assistant_skill_session PRIVATE splatshop_assistant)
            add_test(NAME assistant_skills COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/ai_assistant/skill_session.py" "$<TARGET_FILE:assistant_skill_session>")
            set_tests_properties(assistant_skills PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 45)
            # Optional GPU fixture for tests/editor/truck_skills.py. The test
            # engine hooks exist only in this executable, never in SplatEditor.
            add_executable(assistant_task_panel EXCLUDE_FROM_ALL tests/ai_assistant/task_panel.cpp
                src/ai_assistant/Assistant.cpp src/ai_assistant/TaskPanel.cpp
                libs/imgui/imgui.cpp libs/imgui/imgui_draw.cpp libs/imgui/imgui_widgets.cpp
                libs/imgui/imgui_tables.cpp libs/imgui/backends/imgui_impl_opengl3.cpp
                include/ImageLoader.cpp libs/glew/glew.c)
            target_include_directories(assistant_task_panel PRIVATE libs libs/glew/include libs/imgui libs/imgui/backends)
            target_compile_definitions(assistant_task_panel PRIVATE IMGUI_ENABLE_TEST_ENGINE
                IMGUI_IMPL_OPENGL_LOADER_GLEW GLEW_STATIC)
            target_link_libraries(assistant_task_panel PRIVATE splatshop_assistant Crypt32 glfw opengl32)
        endif()
    endif()
endif()

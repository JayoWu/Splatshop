find_package(CUDAToolkit 12.4 REQUIRED)
add_executable(hybrid_render_tests gpu_occlusion.cpp)
target_include_directories(hybrid_render_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/libs/glm")
target_link_libraries(hybrid_render_tests PRIVATE CUDA::cuda_driver CUDA::nvrtc)
target_compile_definitions(hybrid_render_tests PRIVATE CUDA_INCLUDE_DIR="${CUDAToolkit_INCLUDE_DIRS}")
add_test(NAME hybrid_gpu_occlusion COMMAND hybrid_render_tests)
add_test(NAME tsog_gpu_playback COMMAND hybrid_render_tests --tsog)
add_test(NAME mesh_proxy_gpu COMMAND hybrid_render_tests --mesh-proxy)
set_tests_properties(hybrid_gpu_occlusion tsog_gpu_playback mesh_proxy_gpu PROPERTIES
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" SKIP_RETURN_CODE 77)
if(WIN32)
    set_tests_properties(hybrid_gpu_occlusion tsog_gpu_playback mesh_proxy_gpu PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CUDAToolkit_BIN_DIR}")
endif()

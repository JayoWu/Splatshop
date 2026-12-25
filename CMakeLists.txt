cmake_minimum_required(VERSION 3.22)

project(SplatEditor)
set(CMAKE_CXX_STANDARD 23)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

option(SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR "Enable the GaussianSelector host/UI integration" ON)
option(SPLATSHOP_BUILD_GAUSSIAN_SELECTOR_TESTS "Build the dependency-free GaussianSelector core tests" OFF)
option(SPLATSHOP_FETCH_GAUSSIAN_SELECTOR_DEPS "Fetch pinned GaussianSelector dependencies" ON)
option(SPLATSHOP_BUILD_CAMERA_STUDIO_TESTS "Build Camera Studio tests without a GPU or window" OFF)
option(SPLATSHOP_BUILD_HYBRID_SCENE_TESTS "Build mixed-scene import and CUDA rendering tests" OFF)


# add_subdirectory(./libs/openvr-master)

include(cmake/common.cmake)

##############################################
## SUBPROJECT: Splat Editor
##############################################

set(TARGET_NAME SplatEditor) 

file(GLOB SplatEditor_SOURCES CONFIGURE_DEPENDS 
	src/*.*
	src/actions/*.*
	src/GPUPrefixSums/*.*
	src/GPUSorting/*.*
	src/gui/*.*
	src/render/*.*
	src/scene/*.*
	src/update/*.*
	src/loader/*.*
	src/writer/*.*
	include/*.*
)

if (WIN32)
	list(APPEND SplatEditor_SOURCES
		src/win32/GLRenderer_win32.cpp
		src/win32/OpenVRHelper.cpp
	)
elseif (UNIX)
	list(APPEND SplatEditor_SOURCES
		src/unix/GLRenderer_linux.cpp
	)
endif (WIN32)

add_executable(${TARGET_NAME} ${SplatEditor_SOURCES})
include(cmake/camera_studio.cmake)
include(cmake/tsog.cmake)
include(cmake/mesh_proxy.cmake)
include(cmake/editor.cmake)
include(cmake/mcp.cmake)
include(cmake/ai_assistant.cmake)
include(cmake/truck_tests.cmake)
add_library(hybrid_geometry STATIC src/hybrid_scene/GeometryIO.cpp)
target_include_directories(hybrid_geometry PUBLIC src libs/glm)
target_sources(${TARGET_NAME} PRIVATE src/hybrid_scene/SceneImport.cpp src/hybrid_scene/SceneProject.cpp)
target_link_libraries(${TARGET_NAME} hybrid_geometry)

if(SPLATSHOP_BUILD_HYBRID_SCENE_TESTS)
    enable_testing()
    add_executable(hybrid_geometry_tests tests/hybrid_scene/geometry_io_tests.cpp)
    target_link_libraries(hybrid_geometry_tests PRIVATE hybrid_geometry)
    add_test(NAME hybrid_geometry COMMAND hybrid_geometry_tests)
    add_executable(hybrid_gltf_tests tests/hybrid_scene/gltf_io_tests.cpp
        src/loader/GLBLoader.cpp include/ImageLoader.cpp)
    target_include_directories(hybrid_gltf_tests PRIVATE src include libs libs/glm)
    add_test(NAME hybrid_gltf COMMAND hybrid_gltf_tests)
    add_subdirectory(tests/hybrid_render)
    add_subdirectory(tests/tsog)
endif()

if(MSVC)
	target_compile_options(${TARGET_NAME} PRIVATE /utf-8)
endif()

if(SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR OR SPLATSHOP_BUILD_GAUSSIAN_SELECTOR_TESTS)
	include(cmake/gaussian_selector.cmake)
endif()

if(SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR)
	target_link_libraries(${TARGET_NAME} gaussian_selector_core)
	target_compile_definitions(${TARGET_NAME} PRIVATE SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR=1)
endif()

if (WIN32)
	# set workdir to ../$(SolutionDir), so that .cu files can be monitored/reloaded/compiled
	set_property(TARGET ${TARGET_NAME} PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "$(SolutionDir)..")
endif (WIN32)

target_include_directories(${TARGET_NAME} PRIVATE 
	./include
	./src
)

#enable_language(CUDA)

# add some third-party libraries
ADD_CUDA(${TARGET_NAME})
ADD_OPENGL(${TARGET_NAME})
ADD_GLM(${TARGET_NAME})
ADD_IMGUI(${TARGET_NAME})
ADD_IMPLOT(${TARGET_NAME})
ADD_IMGUIZMO(${TARGET_NAME})
target_include_directories(${TARGET_NAME} PRIVATE ./include)
target_include_directories(${TARGET_NAME} PRIVATE ./libs)

# I give up, let's just include OpenVR like this.
target_include_directories(${TARGET_NAME} PRIVATE ./libs/openvr/headers)
if (WIN32)
	target_link_libraries(${TARGET_NAME} ${CMAKE_CURRENT_SOURCE_DIR}/libs/openvr/lib/win64/openvr_api.lib)
	add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/libs/openvr/bin/win64/openvr_api.dll" "$<TARGET_FILE_DIR:${TARGET_NAME}>"
		COMMENT "POST BUILD: copying openvr folder")
else()
	add_compile_definitions(NO_OPENVR)
endif (WIN32)

if (UNIX)
	find_package(TBB REQUIRED)
	target_link_libraries(${TARGET_NAME} TBB::tbb)
endif (UNIX)

##############################################
## SOME FINAL STUFF
##############################################

# set startup project
set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT SplatEditor)

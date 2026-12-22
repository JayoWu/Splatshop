option(SPLATSHOP_BUILD_MESH_PROXY_TESTS "Test mesh-driven Gaussian editing" OFF)
find_package(Threads REQUIRED)
add_library(mesh_proxy_core STATIC
    src/mesh_proxy/Binding.cpp
    src/mesh_proxy/MeshEdit.cpp
    src/mesh_proxy/Scaffold.cpp)
target_include_directories(mesh_proxy_core PUBLIC src libs/glm)
target_link_libraries(mesh_proxy_core PRIVATE Threads::Threads)
target_link_libraries(${TARGET_NAME} mesh_proxy_core)
target_sources(${TARGET_NAME} PRIVATE src/mesh_proxy/Editor.cpp src/mesh_proxy/Demo.cpp)
if(SPLATSHOP_BUILD_MESH_PROXY_TESTS)
    enable_testing()
    add_executable(mesh_proxy_tests tests/mesh_proxy/proxy_tests.cpp)
    target_link_libraries(mesh_proxy_tests PRIVATE mesh_proxy_core)
    add_test(NAME mesh_proxy COMMAND mesh_proxy_tests)
endif()

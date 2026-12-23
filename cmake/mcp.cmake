option(SPLATSHOP_ENABLE_MCP "Build the opt-in local MCP server" ON)
option(SPLATSHOP_BUILD_MCP_TESTS "Build GPU-independent MCP protocol and loopback tests" OFF)

if(SPLATSHOP_ENABLE_MCP OR SPLATSHOP_BUILD_MCP_TESTS)
    set(SPLATSHOP_HTTPLIB_DIR "" CACHE PATH "Directory containing an offline cpp-httplib 0.28.0 header")
    set(_http_dir "${SPLATSHOP_HTTPLIB_DIR}")
    if(NOT _http_dir)
        set(_http_dir "${CMAKE_BINARY_DIR}/_deps/splatshop-httplib")
        file(MAKE_DIRECTORY "${_http_dir}")
        file(DOWNLOAD "https://raw.githubusercontent.com/yhirose/cpp-httplib/v0.28.0/httplib.h"
            "${_http_dir}/httplib.h" TLS_VERIFY ON TIMEOUT 60
            EXPECTED_HASH SHA256=9e5cafaa227dad5c10e837990a736cecaff03258f50d37067cedeee1dba5d344)
    endif()
    find_package(Threads REQUIRED)
    add_library(splatshop_mcp STATIC src/mcp/Protocol.cpp src/mcp/Server.cpp)
    target_include_directories(splatshop_mcp PUBLIC src libs PRIVATE "${_http_dir}")
    target_link_libraries(splatshop_mcp PRIVATE Threads::Threads)
    if(WIN32)
        target_link_libraries(splatshop_mcp PRIVATE ws2_32)
    endif()
endif()
if(SPLATSHOP_ENABLE_MCP)
    target_sources(${TARGET_NAME} PRIVATE src/mcp/EditorHost.cpp src/mcp/EditorTools.cpp
        src/mcp/ProxyTools.cpp src/mcp/SelectorTools.cpp
        src/mcp/EditTools.cpp src/mcp/ProjectTools.cpp src/mcp/DepthPick.cpp
        src/mcp/SelectionTools.cpp src/mcp/CameraTools.cpp
        src/mcp/HybridTools.cpp src/mcp/RenderTools.cpp)
    target_link_libraries(${TARGET_NAME} splatshop_mcp)
    target_compile_definitions(${TARGET_NAME} PRIVATE SPLATSHOP_ENABLE_MCP=1)
endif()
if(SPLATSHOP_BUILD_MCP_TESTS)
    enable_testing()
    add_executable(mcp_tests tests/mcp/protocol_tests.cpp)
    target_include_directories(mcp_tests PRIVATE "${_http_dir}")
    target_link_libraries(mcp_tests PRIVATE splatshop_mcp)
    add_test(NAME mcp_protocol_loopback COMMAND mcp_tests)
    set_tests_properties(mcp_protocol_loopback PROPERTIES TIMEOUT 25)
endif()

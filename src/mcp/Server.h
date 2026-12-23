#pragma once
#include "Protocol.h"
#include <memory>

namespace splat_mcp {
// HTTP threads only enqueue calls. The application executes them one per
// rendered frame so a subsequent read can observe completed GPU/GUI updates.
class Server {
public:
    Server();
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    int start(int port, const std::string& token);
    void stop();
    bool running() const;
    bool poll(const Registry& registry);
    std::string lastMethod;
    unsigned handled=0;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
std::string base64(const std::string& binary);
} // namespace splat_mcp

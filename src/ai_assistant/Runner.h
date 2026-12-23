#pragma once

#include "mcp/Protocol.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

namespace assistant {
using splat_mcp::Json;

// One worker per turn. The I/O thread can only exchange messages, never touch the editor.
class Runner {
public:
    ~Runner() { stop(); }
    void start(Json request);
    void stop();
    std::optional<Json> next();
    void respond(Json response);
private:
    void run(Json request);
    std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
    std::deque<Json> events;
    std::optional<Json> reply;
    bool cancelled = false;
    void* job = nullptr;
};
} // namespace assistant

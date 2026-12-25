#pragma once

#include "codec/Messages.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

namespace assistant {
using splat_editor::Json;

// One private worker per connection. The I/O thread never touches the editor.
class Runner {
public:
    ~Runner() { stop(); }
    void start(Json request);
    void stop();
    std::optional<Json> next();
    void respond(Json response);
private:
    void run();
    std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
    std::deque<Json> events;
    std::optional<Json> request, reply;
    bool cancelled = false;
    void* job = nullptr;
};
} // namespace assistant

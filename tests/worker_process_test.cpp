#include "app/worker_process.hpp"

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>

namespace {

using namespace std::chrono_literals;

struct CapturedMessage {
    std::mutex mutex;
    std::condition_variable changed;
    nlohmann::json message;

    void capture(const nlohmann::json& value) {
        {
            std::lock_guard lock(mutex);
            message = value;
        }
        changed.notify_all();
    }

    nlohmann::json wait_for(std::string_view code) {
        std::unique_lock lock(mutex);
        const bool received = changed.wait_for(lock, 3s, [&] {
            return message.is_object() && message.value("code", "") == code;
        });
        assert(received);
        return message;
    }
};

} // namespace

int main() {
    {
        CapturedMessage captured;
        oceanscribe::app::WorkerProcess worker;
        std::string error;
        assert(worker.start(
            OCEANSCRIBE_FAKE_PROCESS_WORKER,
            {"oversized-line"},
            [&](const auto& message) { captured.capture(message); },
            error));
        const auto message = captured.wait_for("WORKER_PROTOCOL_LIMIT");
        assert(message.value("recoverable", true) == false);
        worker.stop();
    }

    {
        CapturedMessage captured;
        oceanscribe::app::WorkerProcess worker;
        std::string error;
        assert(worker.start(
            OCEANSCRIBE_FAKE_PROCESS_WORKER,
            {"stderr-exit"},
            [&](const auto& message) { captured.capture(message); },
            error));
        const auto message = captured.wait_for("WORKER_EXITED");
        assert(message.value("message", "").find("distinct worker diagnostic marker") !=
            std::string::npos);
        worker.stop();
    }

    {
        oceanscribe::app::WorkerProcess worker;
        std::string error;
        assert(worker.start(
            OCEANSCRIBE_FAKE_PROCESS_WORKER,
            {"ignore-stop"},
            [](const auto&) {},
            error));
        const auto started = std::chrono::steady_clock::now();
        worker.stop();
        assert(std::chrono::steady_clock::now() - started < 4s);
    }

    return 0;
}

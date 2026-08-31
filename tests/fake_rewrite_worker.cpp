#include <chrono>
#include <iostream>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

namespace {

void emit(nlohmann::json message) {
    if (!message.contains("v")) message["v"] = 1;
    std::cout << message.dump() << '\n' << std::flush;
}

} // namespace

int main(int argc, char** argv) {
    bool fail_load = false;
    bool fail_rewrite = false;
    bool truncate_rewrite = false;
    bool fail_gpu = false;
    bool gpu = false;
    bool hang_ready = false;
    bool slow_ready = false;
    for (int index = 1; index < argc; ++index) {
        if (std::string(argv[index]) == "--model" && index + 1 < argc) {
            const std::string model = argv[++index];
            fail_load = model.find("fail-load") != std::string::npos;
            fail_rewrite = model.find("fail-rewrite") != std::string::npos;
            truncate_rewrite = model.find("truncate-rewrite") != std::string::npos;
            fail_gpu = model.find("fail-gpu") != std::string::npos;
            hang_ready = model.find("hang-ready") != std::string::npos;
            slow_ready = model.find("slow-ready") != std::string::npos;
        } else if (std::string(argv[index]) == "--gpu-layers") {
            gpu = true;
            if (index + 1 < argc) ++index;
        }
    }
    if (hang_ready) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }
    if (slow_ready) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    if (gpu && fail_gpu) {
        emit({
            {"type", "error"},
            {"code", "TEST_GPU_START_FAILED"},
            {"message", "simulated rewrite GPU startup failure"},
            {"recoverable", false},
        });
        return 1;
    }
    if (fail_load) {
        emit({
            {"type", "error"},
            {"code", "MODEL_LOAD_FAILED"},
            {"message", "simulated rewrite model load failure"},
            {"recoverable", false},
        });
        return 1;
    }
    emit({
        {"type", "ready"},
        {"engine", "fake-rewrite"},
        {"modelArchitecture", "fake"},
        {"chatTemplateAvailable", true},
    });
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto command = nlohmann::json::parse(line);
        const std::string type = command.value("type", "");
        if (type == "rewrite") {
            const std::string request = command.value("requestId", "");
            emit({
                {"type", "command_ack"}, {"command", "rewrite"},
                {"id", command.value("id", "")}, {"requestId", request},
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            if (fail_rewrite) {
                emit({
                    {"type", "error"}, {"code", "REWRITE_FAILED"},
                    {"message", "simulated final rewrite failure"},
                    {"recoverable", true}, {"id", command.value("id", "")},
                });
                continue;
            }
            emit({
                {"type", "rewrite_completed"},
                {"id", command.value("id", "")},
                {"requestId", request},
                {"text", truncate_rewrite
                    ? std::string{}
                    : command.value("text", "") == "Keep this text unchanged."
                        ? command.value("text", "")
                        : "Cleaned: " + command.value("text", "")},
            });
        } else if (type == "shutdown") {
            emit({{"type", "shutdown_complete"}});
            return 0;
        }
    }
    return 0;
}

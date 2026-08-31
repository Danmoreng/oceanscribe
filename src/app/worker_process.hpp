#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

namespace oceanscribe::app {

class WorkerProcess {
public:
    using MessageHandler = std::function<void(const nlohmann::json&)>;

    WorkerProcess() = default;
    ~WorkerProcess();

    WorkerProcess(const WorkerProcess&) = delete;
    WorkerProcess& operator=(const WorkerProcess&) = delete;

    bool start(
        const std::string& executable,
        const std::vector<std::string>& arguments,
        MessageHandler handler,
        std::string& error);
    bool send(const nlohmann::json& message, std::string& error);
    void stop();

    [[nodiscard]] bool running() const { return running_.load(); }

private:
#ifdef _WIN32
    using NativeHandle = void*;
    void read_loop(NativeHandle output_handle, MessageHandler handler);
    void stderr_loop(NativeHandle error_handle);

    NativeHandle input_handle_ = nullptr;
    NativeHandle process_handle_ = nullptr;
#else
    void read_loop(int output_fd, MessageHandler handler);
    void stderr_loop(int error_fd);

    int input_fd_ = -1;
    int process_id_ = -1;
#endif
    std::atomic<bool> running_{false};
    std::mutex write_mutex_;
    std::mutex stderr_mutex_;
    std::condition_variable stderr_finished_;
    std::string stderr_tail_;
    bool stderr_done_ = true;
    std::thread reader_;
    std::thread stderr_reader_;
};

} // namespace oceanscribe::app

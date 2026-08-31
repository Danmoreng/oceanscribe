#include "oceanscribe/protocol/jsonl_protocol.hpp"

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

#ifndef _WIN32
#include <csignal>
#endif

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "oversized-line") {
        std::cout << std::string(oceanscribe::protocol::kMaximumLineBytes + 1, 'x') << std::flush;
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }
    if (mode == "stderr-exit") {
        std::cerr << "distinct worker diagnostic marker" << std::endl;
        return 17;
    }
    if (mode == "ignore-stop") {
#ifndef _WIN32
        std::signal(SIGTERM, SIG_IGN);
#endif
        std::cout << R"({"v":1,"type":"ready"})" << std::endl;
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return 2;
}

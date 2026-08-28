#include "app/worker_process.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Json = nlohmann::json;
using namespace std::chrono_literals;

class ProtocolQueue {
public:
    void push(const Json& message) {
        {
            std::lock_guard lock(mutex_);
            messages_.push_back(message);
        }
        condition_.notify_one();
    }

    Json wait_for(
        std::string_view expected_type,
        std::chrono::steady_clock::duration timeout = 180s,
        bool print_messages = false) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::unique_lock lock(mutex_);
        for (;;) {
            if (!condition_.wait_until(lock, deadline, [this] { return !messages_.empty(); })) {
                throw std::runtime_error(
                    "worker timed out before emitting " + std::string(expected_type));
            }
            Json message = std::move(messages_.front());
            messages_.pop_front();
            lock.unlock();
            if (print_messages) {
                std::cout << message.dump(-1, ' ', false) << '\n';
            }
            const std::string type = message.value("type", "");
            if (type == "error") {
                throw std::runtime_error(message.value("message", "worker error"));
            }
            if (type == expected_type) {
                return message;
            }
            lock.lock();
        }
    }

private:
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<Json> messages_;
};

std::map<std::string, std::string> parse_options(
    int argc,
    char** argv,
    int first_argument) {
    std::map<std::string, std::string> options;
    for (int index = first_argument; index < argc; index += 2) {
        const std::string key = argv[index];
        if (!key.starts_with("--") || index + 1 >= argc) {
            throw std::runtime_error("options must use --name VALUE pairs");
        }
        options[key] = argv[index + 1];
    }
    return options;
}

std::string require_option(
    const std::map<std::string, std::string>& options,
    const std::string& name) {
    const auto found = options.find(name);
    if (found == options.end() || found->second.empty()) {
        throw std::runtime_error("missing required option: " + name);
    }
    return found->second;
}

void require_file(const std::string& value, const std::string& description) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(value, error)) {
        throw std::runtime_error(description + " not found: " + value);
    }
}

void send(
    oceanscribe::app::WorkerProcess& process,
    const Json& message) {
    std::string error;
    if (!process.send(message, error)) {
        throw std::runtime_error(error);
    }
}

std::string ascii_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return character < 0x80
            ? static_cast<char>(std::tolower(character))
            : static_cast<char>(character);
    });
    return value;
}

std::string normalized(std::string_view value) {
    std::string result;
    bool pending_space = false;
    for (const unsigned char character : value) {
        if (character < 0x80 && std::isspace(character) != 0) {
            pending_space = !result.empty();
            continue;
        }
        if (pending_space) {
            result.push_back(' ');
            pending_space = false;
        }
        result.push_back(character < 0x80
            ? static_cast<char>(std::tolower(character))
            : static_cast<char>(character));
    }
    return result;
}

bool text_contains(std::string_view text, std::string_view fragment) {
    return text.find(fragment) != std::string_view::npos;
}

std::vector<std::string> lines(std::string_view text) {
    std::vector<std::string> result;
    std::istringstream input{std::string(text)};
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        result.push_back(std::move(line));
    }
    return result;
}

std::vector<std::string> evaluate_check(
    std::string_view output,
    const Json& check) {
    const std::string type = check.at("type").get<std::string>();
    const std::string comparable = normalized(output);
    if (type == "contains") {
        const std::string value = check.at("value").get<std::string>();
        return text_contains(comparable, normalized(value))
            ? std::vector<std::string>{}
            : std::vector<std::string>{"missing required text: " + value};
    }
    if (type == "containsAny") {
        for (const auto& candidate : check.at("values")) {
            if (text_contains(comparable, normalized(candidate.get<std::string>()))) return {};
        }
        return {"missing every accepted alternative"};
    }
    if (type == "notContains") {
        const std::string value = check.at("value").get<std::string>();
        return !text_contains(comparable, normalized(value))
            ? std::vector<std::string>{}
            : std::vector<std::string>{"contains forbidden text: " + value};
    }
    if (type == "equalsNormalized") {
        return comparable == normalized(check.at("value").get<std::string>())
            ? std::vector<std::string>{}
            : std::vector<std::string>{"normalized output changed"};
    }
    if (type == "paragraphBreak") {
        return std::regex_search(std::string(output), std::regex(R"(\n\s*\n)"))
            ? std::vector<std::string>{}
            : std::vector<std::string>{"missing paragraph break"};
    }
    if (type == "regex") {
        const std::string pattern = check.at("value").get<std::string>();
        return std::regex_search(
                   std::string(output),
                   std::regex(pattern, std::regex_constants::icase))
            ? std::vector<std::string>{}
            : std::vector<std::string>{"did not match regex: " + pattern};
    }
    if (type == "unorderedList") {
        const std::regex item_pattern(R"(^\s*-\s+(.+?)\s*$)");
        std::vector<std::string> observed;
        for (const auto& line : lines(output)) {
            std::smatch match;
            if (std::regex_match(line, match, item_pattern)) {
                observed.push_back(normalized(match[1].str()));
            }
        }
        std::vector<std::string> failures;
        if (observed.size() < check.at("items").size()) {
            failures.push_back("too few unordered list items");
        }
        for (const auto& expected_json : check.at("items")) {
            const std::string expected = normalized(expected_json.get<std::string>());
            if (std::none_of(observed.begin(), observed.end(), [&](const auto& item) {
                    return text_contains(item, expected);
                })) {
                failures.push_back("missing unordered list item: " + expected_json.get<std::string>());
            }
        }
        return failures;
    }
    if (type == "orderedList") {
        const std::regex item_pattern(R"(^\s*\d+[.)]\s+(.+?)\s*$)");
        std::vector<std::string> observed;
        for (const auto& line : lines(output)) {
            std::smatch match;
            if (std::regex_match(line, match, item_pattern)) {
                observed.push_back(normalized(match[1].str()));
            }
        }
        std::vector<std::string> failures;
        const auto& expected = check.at("items");
        if (observed.size() < expected.size()) {
            failures.push_back("too few ordered list items");
            return failures;
        }
        for (std::size_t index = 0; index < expected.size(); ++index) {
            const std::string item = normalized(expected[index].get<std::string>());
            if (!text_contains(observed[index], item)) {
                failures.push_back(
                    "ordered list item " + std::to_string(index + 1) +
                    " does not contain: " + expected[index].get<std::string>());
            }
        }
        return failures;
    }
    throw std::runtime_error("unknown benchmark check type: " + type);
}

int run_workers(const std::map<std::string, std::string>& options) {
    const std::string asr_worker = require_option(options, "--asr-worker");
    const std::string rewrite_worker = require_option(options, "--rewrite-worker");
    const std::string asr_model = require_option(options, "--asr-model");
    const std::string rewrite_model = require_option(options, "--rewrite-model");
    require_file(asr_worker, "ASR worker");
    require_file(rewrite_worker, "rewrite worker");
    require_file(asr_model, "ASR model");
    require_file(rewrite_model, "rewrite model");

    ProtocolQueue asr_messages;
    oceanscribe::app::WorkerProcess asr;
    std::string error;
    if (!asr.start(
            asr_worker,
            {"--stdio", "--model", asr_model, "--protocol-version", "1"},
            [&](const Json& message) { asr_messages.push(message); },
            error)) {
        throw std::runtime_error(error);
    }
    asr_messages.wait_for("ready", 180s, true);

    ProtocolQueue rewrite_messages;
    oceanscribe::app::WorkerProcess rewrite;
    if (!rewrite.start(
            rewrite_worker,
            {"--stdio", "--model", rewrite_model, "--protocol-version", "1"},
            [&](const Json& message) { rewrite_messages.push(message); },
            error)) {
        throw std::runtime_error(error);
    }
    rewrite_messages.wait_for("ready", 180s, true);

    send(asr, {{"v", 1}, {"type", "ping"}, {"id", "asr-ping"}});
    asr_messages.wait_for("pong", 10s, true);

    const auto rewrite_text = [&](const std::string& id, const std::string& text) {
        send(rewrite, {
            {"v", 1},
            {"type", "rewrite"},
            {"id", id},
            {"requestId", id},
            {"language", "de"},
            {"text", text},
        });
        return rewrite_messages.wait_for("rewrite_completed", 45s, true)
            .value("text", "");
    };

    const std::string corrected = rewrite_text(
        "rewrite-1", "Ich will äh den Server ändern, nee das Modell ändern.");
    if (corrected.empty() || !text_contains(corrected, "Ich")) {
        throw std::runtime_error("rewrite worker did not preserve the German source language");
    }

    const std::string guarded = rewrite_text(
        "rewrite-language-guard-1",
        "Ein neuer Versuch, was will ich eigentlich ausprobieren? Also ich möchte vor allen Dingen "
        "testen, wie gut die Transkription grundsätzlich ist und auch wie gut die Reviewqualität ist. "
        "Ja, also wie gut kann die L L M den Text korrigieren und umschreiben, dass das, was ich wirklich "
        "gemeint habe, auch am Ende bei rauskommt. Interessant wäre zum Beispiel auch, wenn ich jetzt eine "
        "Liste eine Aufzählung machen möchte: Erstens Butter, zweitens Milch, drittens Kuchen, viertens Brot.");
    const std::string lowered = ascii_lower(guarded);
    for (const std::string_view marker : {
             "a new attempt", "i would", "the transcription", "first, butter"}) {
        if (text_contains(lowered, marker)) {
            throw std::runtime_error("rewrite worker returned an English translation of German input");
        }
    }

    const std::string technical = rewrite_text(
        "rewrite-technical-terms-1",
        "Ich möchte jetzt llama_rewriter.cpp und language_guard.cpp testen, weil die beiden Dateien "
        "für den Rewrite wichtig sind und englische technische Begriffe trotzdem erhalten bleiben sollen.");
    if (!text_contains(technical, "llama_rewriter.cpp") ||
        !text_contains(technical, "language_guard.cpp") || !text_contains(technical, "Ich")) {
        throw std::runtime_error("rewrite worker did not preserve mixed-language technical identifiers");
    }

    send(asr, {{"v", 1}, {"type", "shutdown"}, {"id", "asr-shutdown"}});
    asr_messages.wait_for("shutdown_complete", 10s, true);
    send(rewrite, {{"v", 1}, {"type", "shutdown"}, {"id", "rewrite-shutdown"}});
    rewrite_messages.wait_for("shutdown_complete", 10s, true);
    asr.stop();
    rewrite.stop();
    std::cout << "Concurrent worker smoke test passed.\n";
    return 0;
}

int run_rewrite_model(const std::map<std::string, std::string>& options) {
    const std::string worker = require_option(options, "--worker");
    const std::string model = require_option(options, "--model");
    const std::string corpus = options.contains("--corpus")
        ? options.at("--corpus")
        : std::string(OCEANSCRIBE_SOURCE_ROOT) + "/tests/data/final_cleanup_benchmark.json";
    require_file(worker, "rewrite worker");
    require_file(model, "rewrite model");
    require_file(corpus, "benchmark corpus");

    std::ifstream corpus_stream(corpus, std::ios::binary);
    Json suite;
    corpus_stream >> suite;
    if (suite.value("schemaVersion", 0) != 1 || !suite.contains("cases") ||
        !suite["cases"].is_array()) {
        throw std::runtime_error("unsupported benchmark corpus schema");
    }

    ProtocolQueue messages;
    oceanscribe::app::WorkerProcess process;
    std::string error;
    if (!process.start(
            worker,
            {"--stdio", "--model", model, "--protocol-version", "1", "--context-size", "2048"},
            [&](const Json& message) { messages.push(message); },
            error)) {
        throw std::runtime_error(error);
    }
    const Json ready = messages.wait_for("ready");
    const std::string architecture = ready.value("modelArchitecture", "unknown");
    if (!ready.value("chatTemplateAvailable", false)) {
        throw std::runtime_error("the GGUF does not expose a chat template");
    }
    std::cout << "Loaded architecture=" << architecture << ", chat_template=true\n";

    Json results = Json::array();
    std::size_t passed = 0;
    std::size_t number = 0;
    for (const auto& test_case : suite["cases"]) {
        ++number;
        const std::string request_id = "smoke-" + std::to_string(number);
        const auto started = std::chrono::steady_clock::now();
        std::string output;
        std::vector<std::string> failures;
        try {
            send(process, {
                {"v", 1},
                {"type", "rewrite"},
                {"id", request_id},
                {"requestId", request_id},
                {"sessionId", "smoke-session"},
                {"language", test_case.at("language")},
                {"text", test_case.at("text")},
            });
            output = messages.wait_for("rewrite_completed", 45s).value("text", "");
            if (output.empty()) {
                failures.push_back("worker returned empty text");
            } else {
                for (const auto& check : test_case.at("checks")) {
                    auto check_failures = evaluate_check(output, check);
                    failures.insert(
                        failures.end(), check_failures.begin(), check_failures.end());
                }
            }
        } catch (const std::exception& exception) {
            failures.push_back(exception.what());
        }
        const double elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();
        const bool case_passed = failures.empty();
        if (case_passed) ++passed;
        std::cout << "\n[" << (case_passed ? "PASS" : "FAIL") << "] "
                  << test_case.at("name").get<std::string>() << " ("
                  << std::fixed << std::setprecision(2) << elapsed << "s)\n"
                  << (output.empty() ? "<no output>" : output) << '\n';
        for (const auto& failure : failures) {
            std::cout << "  - " << failure << '\n';
        }
        results.push_back({
            {"id", test_case.at("id")},
            {"name", test_case.at("name")},
            {"passed", case_passed},
            {"elapsedSeconds", elapsed},
            {"output", output},
            {"failures", failures},
        });
    }

    send(process, {{"v", 1}, {"type", "shutdown"}, {"id", "smoke-shutdown"}});
    messages.wait_for("shutdown_complete", 10s);
    process.stop();
    const Json report{
        {"model", std::filesystem::absolute(model).string()},
        {"architecture", architecture},
        {"chatTemplateAvailable", true},
        {"passed", passed},
        {"total", results.size()},
        {"cases", results},
    };
    if (options.contains("--json-report")) {
        const std::filesystem::path report_path = options.at("--json-report");
        if (!report_path.parent_path().empty()) {
            std::filesystem::create_directories(report_path.parent_path());
        }
        std::ofstream report_stream(report_path, std::ios::binary | std::ios::trunc);
        report_stream << report.dump(2) << '\n';
        if (!report_stream) {
            throw std::runtime_error("could not write JSON report: " + report_path.string());
        }
    }
    std::cout << "\nQuality gate: " << passed << '/' << results.size() << " cases passed\n";
    return passed == results.size() ? 0 : 1;
}

void print_usage() {
    std::cout
        << "Usage:\n"
        << "  oceanscribe-model-smoke workers --asr-worker PATH --rewrite-worker PATH"
           " --asr-model PATH --rewrite-model PATH\n"
        << "  oceanscribe-model-smoke rewrite-model --worker PATH --model PATH"
           " [--corpus PATH] [--json-report PATH]\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::string_view(argv[1]) == "--help") {
        print_usage();
        return argc < 2 ? 1 : 0;
    }
    try {
        const std::string command = argv[1];
        const auto options = parse_options(argc, argv, 2);
        if (command == "workers") return run_workers(options);
        if (command == "rewrite-model") return run_rewrite_model(options);
        throw std::runtime_error("unknown command: " + command);
    } catch (const std::exception& exception) {
        std::cerr << "Model smoke test failed: " << exception.what() << '\n';
        return 1;
    }
}

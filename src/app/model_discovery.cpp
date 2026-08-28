#include "app/model_discovery.hpp"
#include "app/language_catalog.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string_view>
#include <vector>

namespace oceanscribe::app {

namespace {

constexpr std::string_view kRewriteModelFilename = "gemma-4-E2B-it-Q4_0.gguf";
constexpr std::string_view kRewriteModelCacheDirectory =
    "models--ggml-org--gemma-4-E2B-it-GGUF/snapshots";

std::filesystem::path EnvironmentPath(const char* name) {
    if (const char* value = std::getenv(name); value && value[0] != '\0') {
        return value;
    }
    return {};
}

std::vector<std::filesystem::path> FindGgufFiles(const std::filesystem::path& root) {
    std::vector<std::filesystem::path> result;
    std::error_code error;
    if (root.empty() || !std::filesystem::exists(root, error)) {
        return result;
    }
    std::filesystem::recursive_directory_iterator iterator(
        root,
        std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end) {
        if (iterator->is_regular_file(error) && iterator->path().extension() == ".gguf") {
            result.push_back(iterator->path());
        }
        iterator.increment(error);
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::filesystem::path HuggingFaceHubCache() {
    if (const auto configured = EnvironmentPath("HF_HUB_CACHE"); !configured.empty()) {
        return configured;
    }
    if (const auto configured = EnvironmentPath("HF_HOME"); !configured.empty()) {
        return configured / "hub";
    }
    if (const auto configured = EnvironmentPath("XDG_CACHE_HOME"); !configured.empty()) {
        return configured / "huggingface/hub";
    }
    if (const auto home = EnvironmentPath("HOME"); !home.empty()) {
        return home / ".cache/huggingface/hub";
    }
#ifdef _WIN32
    if (const auto profile = EnvironmentPath("USERPROFILE"); !profile.empty()) {
        return profile / ".cache/huggingface/hub";
    }
#endif
    return {};
}

std::filesystem::path FindNamedFile(
    const std::filesystem::path& root,
    std::string_view filename) {
    std::error_code error;
    if (root.empty() || !std::filesystem::is_directory(root, error)) {
        return {};
    }

    const auto directly_cached = root / filename;
    if (std::filesystem::is_regular_file(directly_cached, error)) {
        return directly_cached;
    }

    std::vector<std::filesystem::path> candidates;
    std::filesystem::recursive_directory_iterator iterator(
        root,
        std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end) {
        const auto& path = iterator->path();
        if (path.filename() == filename && iterator->is_regular_file(error)) {
            candidates.push_back(path);
        }
        iterator.increment(error);
    }
    std::sort(candidates.begin(), candidates.end());
    return candidates.empty() ? std::filesystem::path{} : candidates.back();
}

std::filesystem::path FindAsrModel() {
    if (const auto configured = EnvironmentPath("OCEANSCRIBE_ASR_MODEL"); !configured.empty()) {
        return configured;
    }
    const auto root = HuggingFaceHubCache() /
        "models--nvidia--nemotron-3.5-asr-streaming-0.6b/snapshots";
    const auto candidates = FindGgufFiles(root);
    return candidates.empty() ? std::filesystem::path{} : candidates.back();
}

std::filesystem::path FindRewriteModel() {
    if (const auto configured = EnvironmentPath("OCEANSCRIBE_REWRITE_MODEL"); !configured.empty()) {
        return configured;
    }
    const auto hub_cache = HuggingFaceHubCache();
    const auto official_snapshots = hub_cache / kRewriteModelCacheDirectory;
    if (const auto official = FindNamedFile(official_snapshots, kRewriteModelFilename);
        !official.empty()) {
        return official;
    }
    const auto directly_cached = hub_cache / kRewriteModelFilename;
    std::error_code error;
    return std::filesystem::is_regular_file(directly_cached, error)
        ? directly_cached
        : std::filesystem::path{};
}

bool IsFile(const std::filesystem::path& path) {
    std::error_code error;
    return !path.empty() && std::filesystem::is_regular_file(path, error);
}

} // namespace

DiscoveryResult DiscoverConfig(int argc, char** argv) {
    const std::filesystem::path project_root = OCEANSCRIBE_PROJECT_ROOT;
    DiscoveryResult result;
#ifdef _WIN32
    result.config.asr_worker = project_root / "build/asr-worker/oceanscribe-asr-worker.exe";
    result.config.rewrite_worker = project_root / "build/rewrite-worker/bin/oceanscribe-rewrite-worker.exe";
#else
    result.config.asr_worker = project_root / "build/asr-worker/oceanscribe-asr-worker";
    result.config.rewrite_worker = project_root / "build/rewrite-worker/bin/oceanscribe-rewrite-worker";
#endif
    result.config.asr_model = FindAsrModel();
    result.config.rewrite_model = FindRewriteModel();
    if (const char* language = std::getenv("OCEANSCRIBE_LANGUAGE"); language && language[0] != '\0') {
        result.config.language = language;
        result.language_overridden = true;
    }

    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        auto require_value = [&](std::filesystem::path& destination) {
            if (index + 1 >= argc) {
                result.error = "Missing value after " + std::string(argument);
                return false;
            }
            destination = argv[++index];
            return true;
        };
        auto require_string = [&](std::string& destination) {
            if (index + 1 >= argc) {
                result.error = "Missing value after " + std::string(argument);
                return false;
            }
            destination = argv[++index];
            return true;
        };
        if (argument == "--asr-model") {
            if (!require_value(result.config.asr_model)) break;
        } else if (argument == "--rewrite-model") {
            if (!require_value(result.config.rewrite_model)) break;
        } else if (argument == "--asr-worker") {
            if (!require_value(result.config.asr_worker)) break;
        } else if (argument == "--rewrite-worker") {
            if (!require_value(result.config.rewrite_worker)) break;
        } else if (argument == "--language") {
            if (!require_string(result.config.language)) break;
            result.language_overridden = true;
        } else if (argument == "--asr-device") {
            std::string value;
            if (!require_string(value)) break;
            if (value != "cpu" && value != "gpu") {
                result.error = "Unsupported ASR device: " + value + " (expected cpu or gpu)";
                break;
            }
            result.config.asr_use_gpu = value == "gpu";
            result.asr_device_overridden = true;
        } else if (argument == "--rewrite-device") {
            std::string value;
            if (!require_string(value)) break;
            if (value != "cpu" && value != "gpu") {
                result.error = "Unsupported rewrite device: " + value + " (expected cpu or gpu)";
                break;
            }
            result.config.rewrite_use_gpu = value == "gpu";
            result.rewrite_device_overridden = true;
        } else if (argument == "--cleanup") {
            std::string value;
            if (!require_string(value)) break;
            if (value != "off" && value != "ai") {
                result.error = "Unsupported cleanup mode: " + value + " (expected off or ai)";
                break;
            }
            result.config.cleanup_mode = ParseCleanupMode(value);
            result.cleanup_mode_overridden = true;
        } else if (argument == "--gpu") {
            result.config.asr_use_gpu = true;
            result.config.rewrite_use_gpu = true;
            result.asr_device_overridden = true;
            result.rewrite_device_overridden = true;
        } else if (argument == "--help" || argument == "-h") {
            result.show_help = true;
        } else if (argument == "--version") {
            result.show_version = true;
        } else if (argument == "--smoke-test") {
            result.smoke_test = true;
        } else {
            result.error = "Unknown argument: " + std::string(argument);
            break;
        }
    }

    if (!result.error.empty() || result.show_help || result.show_version) {
        return result;
    }

    const std::string canonical_language = CanonicalLanguageCode(result.config.language);
    if (canonical_language.empty()) {
        result.error = "Unsupported language setting: " + result.config.language +
            " (expected auto or a supported locale such as de-DE)";
        return result;
    }
    result.config.language = canonical_language;

    std::vector<std::string> missing;
    if (!IsFile(result.config.asr_worker)) missing.push_back("ASR worker");
    if (!IsFile(result.config.asr_model)) missing.push_back("Nemotron ASR model");
    if (!missing.empty()) {
        std::ostringstream message;
        message << "Missing required runtime file" << (missing.size() == 1 ? ": " : "s: ");
        for (std::size_t index = 0; index < missing.size(); ++index) {
            if (index > 0) message << ", ";
            message << missing[index];
        }
        message << ". Build OceanScribe and place the models in the Hugging Face cache"
                   " (HF_HUB_CACHE, HF_HOME/hub, or the standard user cache)."
                   " Explicit --asr-model/--rewrite-model overrides remain available for development.";
        result.error = message.str();
    }
    return result;
}

void ApplyStoredSettings(DiscoveryResult& discovery, const AppSettings& settings) {
    if (!discovery.language_overridden) discovery.config.language = settings.language;
    if (!discovery.cleanup_mode_overridden) {
        discovery.config.cleanup_mode = settings.cleanup_mode;
    }
    if (!discovery.asr_device_overridden) {
        discovery.config.asr_use_gpu = settings.asr_device == ComputeDevice::Gpu;
    }
    if (!discovery.rewrite_device_overridden) {
        discovery.config.rewrite_use_gpu = settings.rewrite_device == ComputeDevice::Gpu;
    }
}

const char* CommandLineHelp() {
    return
        "Usage: oceanscribe [options]\n"
        "  --asr-model PATH       Override the Nemotron GGUF path\n"
        "  --rewrite-model PATH   Override the rewrite GGUF path\n"
        "  --asr-worker PATH      Override the ASR worker binary\n"
        "  --rewrite-worker PATH  Override the rewrite worker binary\n"
        "  --language CODE        Initial language: auto or a supported locale (for example de-DE)\n"
        "  --asr-device DEVICE    Speech device: cpu or gpu\n"
        "  --rewrite-device DEVICE Cleanup device: cpu or gpu\n"
        "  --cleanup MODE         Cleanup mode: off or ai\n"
        "  --gpu                  Use the GPU for both workers\n"
        "  --smoke-test           Load the workers required by the current settings\n"
        "  --version              Show the OceanScribe version\n"
        "  --help                 Show this help\n";
}

} // namespace oceanscribe::app

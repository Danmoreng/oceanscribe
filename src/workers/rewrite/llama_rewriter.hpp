#pragma once

#include "rewrite_contract.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

struct llama_context;
struct llama_model;
struct llama_vocab;
struct common_chat_templates;

namespace oceanscribe::rewrite {

class LlamaRewriter {
public:
    LlamaRewriter();
    ~LlamaRewriter();

    LlamaRewriter(const LlamaRewriter&) = delete;
    LlamaRewriter& operator=(const LlamaRewriter&) = delete;

    bool load(
        const std::string& model_path,
        int gpu_layers,
        std::uint32_t context_size,
        std::string& error);
    bool rewrite(
        const std::string& transcript,
        const std::string& source_language,
        std::uint32_t maximum_output_tokens,
        std::string& output,
        std::string& error);
    [[nodiscard]] const std::string& model_architecture() const;
    [[nodiscard]] bool has_chat_template() const;

private:
    bool generate(
        const std::string& prompt,
        std::uint32_t maximum_output_tokens,
        std::chrono::steady_clock::time_point deadline,
        std::string& output,
        std::string& error);
    bool evaluate_prompt(
        const std::string& prompt,
        std::uint32_t reserved_output_tokens,
        std::string& error);
    bool prime_final_prompt_cache(std::string& error);
    std::string format_final_prompt(
        const std::string& source_language,
        const std::string& transcript,
        std::string& error) const;
    std::string format_chat_prompt(
        const char* system_prompt,
        const std::string& user_message,
        std::string& error) const;

    llama_model* model_ = nullptr;
    llama_context* context_ = nullptr;
    const llama_vocab* vocabulary_ = nullptr;
    common_chat_templates* chat_templates_ = nullptr;
    std::vector<std::int32_t> cached_prompt_prefix_tokens_;
    std::vector<std::uint8_t> cached_prompt_state_;
    std::vector<std::int32_t> live_prompt_tokens_;
    bool live_prompt_cache_available_ = false;
    std::string model_architecture_;
    bool has_chat_template_ = false;
};

} // namespace oceanscribe::rewrite

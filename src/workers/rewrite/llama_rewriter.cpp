#include "llama_rewriter.hpp"

#include "rewrite_contract.hpp"
#include "technical_literals.hpp"

#include <chat.h>
#include <common.h>
#include <llama.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <vector>

namespace oceanscribe::rewrite {

namespace {

constexpr const char* kFinalCleanupSystemPrompt = R"(You are a multilingual local text editor. Clean one complete voice dictation after recording has stopped.

The user message is JSON data with "language" and "transcript" containing one complete voice dictation. Return exactly one JSON object: {"text":"the complete cleaned transcript"}.

Preserve the speaker's language, meaning, facts, names, numbers, URLs, paths, commands, identifiers, and protected placeholders. Never summarize, answer the dictation, add facts, or omit meaningful content.

Make the transcript look like text the speaker intended to type, in the same language or natural mixture of languages:
- remove filler words, accidental repetitions, abandoned starts, and wording superseded by a correction;
- improve punctuation, capitalization, grammar, and readability;
- keep the speaker's tone and wording when they are already clear.

Infer spoken punctuation, line-break, paragraph, list, correction, replacement, and deletion commands from their meaning and context in the transcript's language. Execute clear commands instead of writing the command wording. Preserve ambiguous wording as ordinary dictated content rather than guessing.

Return only the required JSON object.)";

constexpr auto kMaximumGenerationTime = std::chrono::seconds(30);
constexpr std::string_view kThinkingStart = "<think>";
constexpr std::string_view kThinkingEnd = "</think>";

std::string trim(std::string text) {
    const auto is_space = [](unsigned char value) { return std::isspace(value) != 0; };
    text.erase(text.begin(), std::find_if_not(text.begin(), text.end(), is_space));
    text.erase(std::find_if_not(text.rbegin(), text.rend(), is_space).base(), text.end());
    return text;
}

bool remove_thinking_prefix(std::string& text, std::string& error) {
    text = trim(std::move(text));
    if (!text.starts_with(kThinkingStart)) {
        return true;
    }

    const auto end = text.find(kThinkingEnd);
    if (end == std::string::npos) {
        text.clear();
        error = "rewrite model did not leave thinking mode";
        return false;
    }
    text = trim(text.substr(end + kThinkingEnd.size()));
    return true;
}

void replace_all(std::string& text, const std::string& from, const std::string& to) {
    for (std::size_t position = 0;
         (position = text.find(from, position)) != std::string::npos;
         position += to.size()) {
        text.replace(position, from.size(), to);
    }
}

std::string protect_transcript(
    const std::string& source,
    ProtectedTranscript& combined) {
    auto part = protect_technical_literals(source);
    const std::size_t offset = combined.placeholders.size();
    for (std::size_t index = 0; index < part.placeholders.size(); ++index) {
        const std::string replacement =
            technical_literal_placeholder(offset + index);
        replace_all(part.text, part.placeholders[index], replacement);
        combined.placeholders.push_back(replacement);
        combined.literals.push_back(part.literals[index]);
    }
    return part.text;
}

} // namespace

LlamaRewriter::LlamaRewriter() {
    llama_backend_init();
}

LlamaRewriter::~LlamaRewriter() {
    if (chat_templates_) {
        common_chat_templates_free(chat_templates_);
    }
    if (context_) {
        llama_free(context_);
    }
    if (model_) {
        llama_model_free(model_);
    }
    llama_backend_free();
}

bool LlamaRewriter::load(
    const std::string& model_path,
    int gpu_layers,
    std::uint32_t context_size,
    std::string& error) {
    error.clear();
    if (chat_templates_) {
        common_chat_templates_free(chat_templates_);
        chat_templates_ = nullptr;
    }
    if (context_) {
        llama_free(context_);
        context_ = nullptr;
    }
    cached_prompt_prefix_tokens_.clear();
    cached_prompt_state_.clear();
    live_prompt_tokens_.clear();
    live_prompt_cache_available_ = false;
    if (model_) {
        llama_model_free(model_);
        model_ = nullptr;
    }

    auto model_params = llama_model_default_params();
    model_params.n_gpu_layers = gpu_layers;
    model_ = llama_model_load_from_file(model_path.c_str(), model_params);
    if (!model_) {
        error = "llama.cpp could not load the GGUF model: " + model_path;
        return false;
    }
    vocabulary_ = llama_model_get_vocab(model_);
    char architecture[128]{};
    if (llama_model_meta_val_str(
            model_, "general.architecture", architecture, sizeof(architecture)) >= 0) {
        model_architecture_ = architecture;
    } else {
        model_architecture_.clear();
    }
    has_chat_template_ = llama_model_chat_template(model_, nullptr) != nullptr;
    try {
        auto templates = common_chat_templates_init(model_, {});
        chat_templates_ = templates.release();
    } catch (const std::exception& exception) {
        error = std::string("llama.cpp could not initialize the model Jinja chat template: ") +
            exception.what();
        llama_model_free(model_);
        model_ = nullptr;
        vocabulary_ = nullptr;
        has_chat_template_ = false;
        return false;
    }

    auto context_params = llama_context_default_params();
    context_params.n_ctx = context_size;
    context_params.n_batch = context_size;
    context_params.n_ubatch = std::min<std::uint32_t>(context_size, 512);
    const int worker_threads = std::max(1, common_cpu_get_num_math());
    context_params.n_threads = std::min(worker_threads, 4);
    context_params.n_threads_batch = worker_threads;

    context_ = llama_init_from_model(model_, context_params);
    if (!context_) {
        error = "llama.cpp could not create an inference context";
        common_chat_templates_free(chat_templates_);
        chat_templates_ = nullptr;
        llama_model_free(model_);
        model_ = nullptr;
        vocabulary_ = nullptr;
        return false;
    }

    // Evaluate and snapshot the immutable final-cleanup prefix before reporting
    // ready. A sequence-state snapshot also covers Gemma 4's recurrent layers,
    // for which removing only part of the live KV sequence is not supported.
    if (!prime_final_prompt_cache(error)) {
        llama_free(context_);
        context_ = nullptr;
        common_chat_templates_free(chat_templates_);
        chat_templates_ = nullptr;
        llama_model_free(model_);
        model_ = nullptr;
        vocabulary_ = nullptr;
        cached_prompt_prefix_tokens_.clear();
        cached_prompt_state_.clear();
        live_prompt_tokens_.clear();
        live_prompt_cache_available_ = false;
        return false;
    }
    return true;
}

const std::string& LlamaRewriter::model_architecture() const {
    return model_architecture_;
}

bool LlamaRewriter::has_chat_template() const {
    return has_chat_template_;
}

bool LlamaRewriter::rewrite(
    const std::string& transcript,
    const std::string& source_language,
    std::uint32_t maximum_output_tokens,
    std::string& output,
    std::string& error) {
    output.clear();
    error.clear();
    if (!model_ || !context_ || !vocabulary_) {
        error = "rewrite model is not loaded";
        return false;
    }
    if (transcript.empty()) {
        error = "final transcript must not be empty";
        return false;
    }

    ProtectedTranscript protected_transcript;
    const std::string protected_text =
        protect_transcript(transcript, protected_transcript);
    const auto prompt = format_final_prompt(source_language, protected_text, error);
    if (!error.empty()) return false;

    const int transcript_tokens = -llama_tokenize(
        vocabulary_,
        transcript.c_str(),
        static_cast<int>(transcript.size()),
        nullptr,
        0,
        false,
        true);
    const auto dynamic_output_tokens = std::min<std::uint32_t>(
        maximum_output_tokens,
        32U + 2U * static_cast<std::uint32_t>(std::max(transcript_tokens, 1)));
    const auto deadline = std::chrono::steady_clock::now() + kMaximumGenerationTime;
    std::string model_output;
    if (!generate(prompt, dynamic_output_tokens, deadline, model_output, error)) {
        return false;
    }
    if (!parse_rewrite_json(model_output, true, output, error)) {
        return false;
    }
    if (!restore_technical_literals(protected_transcript, output, error)) {
        return false;
    }
    if (!validate_rewrite(transcript, output, error)) {
        output.clear();
        return false;
    }
    return true;
}

bool LlamaRewriter::generate(
    const std::string& prompt,
    std::uint32_t maximum_output_tokens,
    std::chrono::steady_clock::time_point deadline,
    std::string& output,
    std::string& error) {
    output.clear();

    if (!evaluate_prompt(prompt, maximum_output_tokens, error)) {
        return false;
    }

    llama_sampler* sampler = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler* grammar = llama_sampler_init_grammar(
        vocabulary_, rewrite_json_grammar(), "root");
    if (!grammar) {
        llama_sampler_free(sampler);
        error = "llama.cpp could not initialize the rewrite JSON grammar";
        return false;
    }
    llama_sampler_chain_add(sampler, grammar);
    llama_sampler_chain_add(sampler, llama_sampler_init_greedy());
    for (std::uint32_t generated = 0; generated < maximum_output_tokens; ++generated) {
        if (std::chrono::steady_clock::now() >= deadline) {
            llama_sampler_free(sampler);
            output.clear();
            error = "rewrite request exceeded the 30-second final cleanup limit";
            return false;
        }
        const llama_token token = llama_sampler_sample(sampler, context_, -1);
        if (llama_vocab_is_eog(vocabulary_, token)) {
            break;
        }

        std::vector<char> piece(256);
        int piece_size = llama_token_to_piece(
            vocabulary_, token, piece.data(), static_cast<int>(piece.size()), 0, true);
        if (piece_size < 0) {
            piece.resize(static_cast<std::size_t>(-piece_size));
            piece_size = llama_token_to_piece(
                vocabulary_, token, piece.data(), static_cast<int>(piece.size()), 0, true);
        }
        if (piece_size < 0) {
            llama_sampler_free(sampler);
            error = "llama.cpp could not decode a generated token";
            return false;
        }
        output.append(piece.data(), static_cast<std::size_t>(piece_size));

        std::string parsed_text;
        std::string parse_error;
        if (parse_rewrite_json(output, false, parsed_text, parse_error)) {
            break;
        }

        auto next_batch = llama_batch_get_one(const_cast<llama_token*>(&token), 1);
        if (llama_decode(context_, next_batch) != 0) {
            llama_sampler_free(sampler);
            error = "llama.cpp failed while generating the rewrite";
            return false;
        }
    }

    llama_sampler_free(sampler);
    if (!remove_thinking_prefix(output, error)) {
        return false;
    }
    if (output.empty()) {
        error = "rewrite model returned an empty response";
        return false;
    }
    return true;
}

bool LlamaRewriter::evaluate_prompt(
    const std::string& prompt,
    std::uint32_t reserved_output_tokens,
    std::string& error) {
    const int token_count = -llama_tokenize(
        vocabulary_, prompt.c_str(), static_cast<int>(prompt.size()), nullptr, 0, true, true);
    if (token_count <= 0) {
        error = "llama.cpp could not size the tokenized prompt";
        return false;
    }
    if (static_cast<std::uint32_t>(token_count) + reserved_output_tokens >
        llama_n_ctx(context_)) {
        error = "rewrite request exceeds the configured context window";
        return false;
    }

    std::vector<llama_token> prompt_tokens(static_cast<std::size_t>(token_count));
    if (llama_tokenize(
            vocabulary_,
            prompt.c_str(),
            static_cast<int>(prompt.size()),
            prompt_tokens.data(),
            static_cast<int>(prompt_tokens.size()),
            true,
            true) < 0) {
        error = "llama.cpp could not tokenize the prompt";
        return false;
    }

    llama_memory_t memory = llama_get_memory(context_);
    std::size_t reusable_tokens = 0;
    bool reused_live_cache = false;
    if (live_prompt_cache_available_) {
        const std::size_t comparable =
            std::min(live_prompt_tokens_.size(), prompt_tokens.size());
        while (reusable_tokens < comparable &&
               live_prompt_tokens_[reusable_tokens] == prompt_tokens[reusable_tokens]) {
            ++reusable_tokens;
        }
        if (reusable_tokens == prompt_tokens.size() && reusable_tokens > 0) {
            --reusable_tokens;
        }
        if (reusable_tokens > 0) {
            reused_live_cache = llama_memory_seq_rm(
                memory, 0, static_cast<llama_pos>(reusable_tokens), -1);
        }
    }
    if (!reused_live_cache) {
        llama_memory_clear(memory, false);
        reusable_tokens = 0;
        if (!cached_prompt_state_.empty() &&
            cached_prompt_prefix_tokens_.size() < prompt_tokens.size() &&
            std::equal(
                cached_prompt_prefix_tokens_.begin(),
                cached_prompt_prefix_tokens_.end(),
                prompt_tokens.begin())) {
            const std::size_t restored = llama_state_seq_set_data(
                context_, cached_prompt_state_.data(), cached_prompt_state_.size(), 0);
            if (restored == cached_prompt_state_.size()) {
                reusable_tokens = cached_prompt_prefix_tokens_.size();
            } else {
                llama_memory_clear(memory, false);
            }
        }
    }

    auto batch = llama_batch_get_one(
        prompt_tokens.data() + reusable_tokens,
        static_cast<int>(prompt_tokens.size() - reusable_tokens));
    if (llama_decode(context_, batch) != 0) {
        llama_memory_clear(memory, false);
        live_prompt_tokens_.clear();
        live_prompt_cache_available_ = false;
        error = "llama.cpp failed while evaluating the rewrite prompt";
        return false;
    }
    live_prompt_tokens_.assign(prompt_tokens.begin(), prompt_tokens.end());
    live_prompt_cache_available_ = true;
    return true;
}

bool LlamaRewriter::prime_final_prompt_cache(std::string& error) {
    const auto first_probe = format_final_prompt(
        "oceanscribe-prefix-probe-a", "oceanscribe-prefix-probe-a", error);
    if (!error.empty()) return false;
    const auto second_probe = format_final_prompt(
        "oceanscribe-prefix-probe-b", "oceanscribe-prefix-probe-b", error);
    if (!error.empty()) return false;

    const auto tokenize = [this, &error](
        const std::string& prompt,
        std::vector<llama_token>& tokens) {
        const int count = -llama_tokenize(
            vocabulary_, prompt.c_str(), static_cast<int>(prompt.size()),
            nullptr, 0, true, true);
        if (count <= 0) {
            error = "llama.cpp could not tokenize the cleanup cache prefix";
            return false;
        }
        tokens.resize(static_cast<std::size_t>(count));
        if (llama_tokenize(
                vocabulary_, prompt.c_str(), static_cast<int>(prompt.size()),
                tokens.data(), count, true, true) < 0) {
            error = "llama.cpp could not tokenize the cleanup cache prefix";
            return false;
        }
        return true;
    };

    std::vector<llama_token> first_tokens;
    std::vector<llama_token> second_tokens;
    if (!tokenize(first_probe, first_tokens) || !tokenize(second_probe, second_tokens)) {
        return false;
    }
    std::size_t prefix_size = 0;
    const std::size_t comparable = std::min(first_tokens.size(), second_tokens.size());
    while (prefix_size < comparable &&
           first_tokens[prefix_size] == second_tokens[prefix_size]) {
        ++prefix_size;
    }
    if (prefix_size == 0 || prefix_size >= llama_n_ctx(context_)) {
        error = "llama.cpp could not identify a reusable cleanup prompt prefix";
        return false;
    }

    llama_memory_t memory = llama_get_memory(context_);
    llama_memory_clear(memory, false);
    auto batch = llama_batch_get_one(first_tokens.data(), static_cast<int>(prefix_size));
    if (llama_decode(context_, batch) != 0) {
        llama_memory_clear(memory, false);
        error = "llama.cpp could not evaluate the cleanup cache prefix";
        return false;
    }

    const std::size_t state_size = llama_state_seq_get_size(context_, 0);
    if (state_size == 0) {
        llama_memory_clear(memory, false);
        error = "llama.cpp returned an empty cleanup prefix state";
        return false;
    }
    cached_prompt_state_.resize(state_size);
    const std::size_t saved = llama_state_seq_get_data(
        context_, cached_prompt_state_.data(), cached_prompt_state_.size(), 0);
    if (saved != cached_prompt_state_.size()) {
        cached_prompt_state_.clear();
        llama_memory_clear(memory, false);
        error = "llama.cpp could not save the cleanup prefix state";
        return false;
    }
    cached_prompt_prefix_tokens_.assign(
        first_tokens.begin(), first_tokens.begin() + prefix_size);
    // Keep the primed prefix live for the first request. The serialized state
    // remains available as a fallback if a later partial cache trim is not
    // supported by the loaded model's memory implementation.
    live_prompt_tokens_ = cached_prompt_prefix_tokens_;
    live_prompt_cache_available_ = true;
    return true;
}

std::string LlamaRewriter::format_final_prompt(
    const std::string& source_language,
    const std::string& transcript,
    std::string& error) const {
    const std::string user_message =
        "Clean this complete dictation:\n" + nlohmann::json{
            {"language", source_language},
            {"transcript", transcript},
        }.dump();
    return format_chat_prompt(kFinalCleanupSystemPrompt, user_message, error);
}

std::string LlamaRewriter::format_chat_prompt(
    const char* system_prompt,
    const std::string& user_message,
    std::string& error) const {
    if (!chat_templates_) {
        return std::string(system_prompt) + "\n\n" + user_message + "\n\nJSON:\n";
    }

    common_chat_templates_inputs inputs;
    inputs.messages = {
        common_chat_msg{.role = "system", .content = system_prompt},
        common_chat_msg{.role = "user", .content = user_message},
    };
    inputs.add_generation_prompt = true;
    inputs.use_jinja = true;
    inputs.enable_thinking = false;
    try {
        return common_chat_templates_apply(chat_templates_, inputs).prompt;
    } catch (const std::exception& exception) {
        error = std::string("llama.cpp could not apply the model Jinja chat template: ") +
            exception.what();
        return {};
    }
}

} // namespace oceanscribe::rewrite

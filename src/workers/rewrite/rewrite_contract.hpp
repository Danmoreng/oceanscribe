#pragma once

#include <string>
#include <string_view>

namespace oceanscribe::rewrite {

[[nodiscard]] const char* rewrite_json_grammar();
bool parse_rewrite_json(
    std::string_view response,
    bool meaningful_input,
    std::string& rewritten_text,
    std::string& error);
bool validate_rewrite(
    std::string_view input,
    std::string_view rewritten_text,
    std::string& error);

} // namespace oceanscribe::rewrite

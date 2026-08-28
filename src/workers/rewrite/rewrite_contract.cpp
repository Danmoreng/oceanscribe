#include "rewrite_contract.hpp"

#include "technical_literals.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <vector>

namespace oceanscribe::rewrite {

namespace {

bool valid_utf8(std::string_view text) {
    for (std::size_t index = 0; index < text.size();) {
        const auto first = static_cast<unsigned char>(text[index]);
        std::size_t continuation_count = 0;
        std::uint32_t code_point = 0;
        if (first <= 0x7F) {
            ++index;
            continue;
        } else if ((first & 0xE0) == 0xC0) {
            continuation_count = 1;
            code_point = first & 0x1F;
        } else if ((first & 0xF0) == 0xE0) {
            continuation_count = 2;
            code_point = first & 0x0F;
        } else if ((first & 0xF8) == 0xF0) {
            continuation_count = 3;
            code_point = first & 0x07;
        } else {
            return false;
        }
        if (index + continuation_count >= text.size()) return false;
        for (std::size_t offset = 1; offset <= continuation_count; ++offset) {
            const auto next = static_cast<unsigned char>(text[index + offset]);
            if ((next & 0xC0) != 0x80) return false;
            code_point = (code_point << 6) | (next & 0x3F);
        }
        const std::uint32_t minimum = continuation_count == 1
            ? 0x80U : continuation_count == 2 ? 0x800U : 0x10000U;
        if (code_point < minimum || code_point > 0x10FFFFU ||
            (code_point >= 0xD800U && code_point <= 0xDFFFU)) {
            return false;
        }
        index += continuation_count + 1;
    }
    return true;
}

std::string ascii_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return character < 0x80
            ? static_cast<char>(std::tolower(character))
            : static_cast<char>(character);
    });
    return value;
}

bool ordered_list_number(std::string_view text, std::size_t begin, std::size_t end) {
    std::size_t line_start = begin;
    while (line_start > 0 && text[line_start - 1] != '\n' && text[line_start - 1] != '\r') {
        --line_start;
    }
    const bool at_line_start = std::all_of(
        text.begin() + static_cast<std::ptrdiff_t>(line_start),
        text.begin() + static_cast<std::ptrdiff_t>(begin),
        [](char character) { return character == ' ' || character == '\t'; });
    return at_line_start && end + 1 < text.size() && text[end] == '.' && text[end + 1] == ' ';
}

std::map<std::string, std::size_t> numeric_anchors(
    std::string_view text,
    bool ignore_ordered_list_numbers) {
    std::map<std::string, std::size_t> result;
    for (std::size_t index = 0; index < text.size();) {
        if (std::isdigit(static_cast<unsigned char>(text[index])) == 0) {
            ++index;
            continue;
        }
        const std::size_t begin = index;
        while (index < text.size() &&
               std::isdigit(static_cast<unsigned char>(text[index])) != 0) {
            ++index;
        }
        if (!ignore_ordered_list_numbers || !ordered_list_number(text, begin, index)) {
            ++result[std::string(text.substr(begin, index - begin))];
        }
    }
    return result;
}

std::set<std::string> anchor_components(std::string_view text) {
    std::set<std::string> result;
    for (std::size_t index = 0; index < text.size();) {
        while (index < text.size() &&
               std::isalnum(static_cast<unsigned char>(text[index])) == 0 &&
               static_cast<unsigned char>(text[index]) < 0x80) {
            ++index;
        }
        const std::size_t begin = index;
        while (index < text.size()) {
            const auto character = static_cast<unsigned char>(text[index]);
            if (character < 0x80 && std::isalnum(character) == 0) break;
            ++index;
        }
        if (begin < index) {
            result.insert(ascii_lower(std::string(text.substr(begin, index - begin))));
        }
    }
    return result;
}

bool valid_technical_anchors(
    std::string_view input,
    std::string_view rewritten_text,
    std::string& error) {
    const auto source = protect_technical_literals(input);
    const auto output = protect_technical_literals(rewritten_text);
    std::map<std::string, std::size_t> source_counts;
    std::map<std::string, std::size_t> output_counts;
    for (const auto& literal : source.literals) ++source_counts[ascii_lower(literal)];
    for (const auto& literal : output.literals) ++output_counts[ascii_lower(literal)];
    const auto components = anchor_components(input);

    for (const auto& [literal, count] : output_counts) {
        const auto source_match = source_counts.find(literal);
        if (source_match != source_counts.end()) {
            if (count > source_match->second) {
                error = "rewrite duplicated a technical anchor";
                return false;
            }
            continue;
        }
        if (count > 1) {
            error = "rewrite duplicated a reconstructed technical anchor";
            return false;
        }
        for (const auto& component : anchor_components(literal)) {
            if (!components.contains(component)) {
                error = "rewrite introduced a technical anchor component absent from input";
                return false;
            }
        }
    }
    return true;
}

} // namespace

const char* rewrite_json_grammar() {
    return R"GBNF(
root ::= ws "{" ws "\"text\"" ws ":" ws string ws "}" ws
string ::= "\"" chars "\""
chars ::= char*
char ::= [^"\\\x00-\x1F] | "\\" (["\\/bfnrt] | "u" hex hex hex hex)
hex ::= [0-9a-fA-F]
ws ::= [ \t\n\r]*
)GBNF";
}

bool parse_rewrite_json(
    std::string_view response,
    bool meaningful_input,
    std::string& rewritten_text,
    std::string& error) {
    rewritten_text.clear();
    error.clear();
    try {
        const auto parsed = nlohmann::json::parse(response);
        if (!parsed.is_object() || parsed.size() != 1 ||
            !parsed.contains("text") || !parsed["text"].is_string()) {
            error = "rewrite response must contain exactly one text string";
            return false;
        }
        rewritten_text = parsed["text"].get<std::string>();
    } catch (const nlohmann::json::exception& exception) {
        error = std::string("rewrite response is not valid JSON: ") + exception.what();
        return false;
    }
    if (meaningful_input && rewritten_text.empty()) {
        error = "rewrite response returned empty text for non-empty input";
        return false;
    }
    return true;
}

bool validate_rewrite(
    std::string_view input,
    std::string_view rewritten_text,
    std::string& error) {
    error.clear();
    if (!valid_utf8(rewritten_text)) {
        error = "rewrite response is not valid UTF-8";
        return false;
    }
    if (rewritten_text.find("<think>") != std::string_view::npos ||
        rewritten_text.find("</think>") != std::string_view::npos ||
        rewritten_text.find("```") != std::string_view::npos) {
        error = "rewrite response contains model commentary or a code fence";
        return false;
    }
    const auto source_numbers = numeric_anchors(input, false);
    const auto output_numbers = numeric_anchors(rewritten_text, true);
    for (const auto& [number, count] : output_numbers) {
        const auto source = source_numbers.find(number);
        if (source == source_numbers.end() || count > source->second) {
            error = "rewrite introduced or duplicated a numeric anchor";
            return false;
        }
    }
    return valid_technical_anchors(input, rewritten_text, error);
}

} // namespace oceanscribe::rewrite

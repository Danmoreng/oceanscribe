#include "workers/rewrite/rewrite_contract.hpp"

#include <cassert>
#include <iostream>

int main() {
    using oceanscribe::rewrite::parse_rewrite_json;
    using oceanscribe::rewrite::validate_rewrite;

    std::string replacement;
    std::string error;
    assert(parse_rewrite_json(
        R"({"text":"Absatz eins.\n\n- Brot"})",
        true,
        replacement,
        error));
    assert(replacement == "Absatz eins.\n\n- Brot");

    assert(!parse_rewrite_json(
        R"({"text":"Text","explanation":"no"})", true, replacement, error));
    assert(!parse_rewrite_json(R"({"text":""})", true, replacement, error));
    assert(!parse_rewrite_json("not json", true, replacement, error));
    assert(parse_rewrite_json(R"({"text":""})", false, replacement, error));

    const std::string technical_input =
        "Set OCEANSCRIBE_REWRITE_MODEL to C colon slash models slash "
        "Qwen3.5-0.8B-Q8_0 dot gguf for 800 MB";
    assert(validate_rewrite(
        technical_input,
        "Set OCEANSCRIBE_REWRITE_MODEL to C:/models/Qwen3.5-0.8B-Q8_0.gguf for 800 MB.",
        error));
    assert(!validate_rewrite(
        technical_input,
        "Set OCEANSCRIBE_REWRITE_MODEL to C:/private/Qwen3.5-0.8B-Q8_0.gguf for 800 MB.",
        error));
    assert(!validate_rewrite(
        technical_input,
        "Set OCEANSCRIBE_REWRITE_MODEL to C:/models/Qwen3.5-0.8B-Q8_0.gguf for 18 MB.",
        error));
    assert(!validate_rewrite(
        technical_input,
        "Set OCEANSCRIBE_REWRITE_MODEL twice: OCEANSCRIBE_REWRITE_MODEL.",
        error));

    const std::string list_input =
        "three tasks load the model clean the text insert the result";
    assert(validate_rewrite(
        list_input,
        "  1. Load the model.\n  2. Clean the text.\n  3. Insert the result.",
        error));
    assert(!validate_rewrite(
        list_input,
        "```text\nLoad the model.\n```",
        error));

    std::string invalid_utf8 = "Text";
    invalid_utf8.push_back(static_cast<char>(0xC3));
    assert(!validate_rewrite(list_input, invalid_utf8, error));

    std::cout << "Rewrite contract tests passed\n";
    return 0;
}

# Cleanup model status

OceanScribe's AI cleanup is an opt-in development feature. `Off` remains the
default until the current model passes a broader multilingual quality corpus.

## Current candidate

- model: `ggml-org/gemma-4-E2B-it-GGUF`
- file: `gemma-4-E2B-it-Q4_0.gguf`
- runtime: pinned llama.cpp with canonical Jinja evaluation
- decoding: greedy, grammar-constrained JSON
- thinking: disabled
- CPU generation threads: 4
- worker deadline: 30 seconds
- controller deadline: 35 seconds

Gemma 4 E2B IT has passed Windows CPU compatibility smoke tests for German
filler removal and explicit self-correction. The prompt-prefix cache reduces
repeated request latency, but output generation remains the dominant cost.
Compatibility and a small number of successful examples are not a production
quality decision.

## Safety contract

Cleanup intentionally has no language-specific correction dictionary or spoken
command table. The worker:

- requires one grammar-constrained JSON string result;
- protects and restores technical literals;
- rejects invalid UTF-8, reasoning tags, and code fences;
- rejects introduced or duplicated numeric anchors;
- rejects technical anchor components absent from the dictated input;
- treats every failure as recoverable so the raw transcript is preserved.

Language-independent validation cannot prove that every correction preserves
the intended meaning. Model
quality therefore remains responsible for punctuation, formatting, filler
removal, self-correction, and spoken structure.

## Historical measurements

Earlier Qwen3.5 0.8B and 2B experiments established the protocol and validation
harness but did not pass the required correction, ordered-list, and technical-path
cases consistently. They are no longer runtime candidates and
their exploratory prompt logs are intentionally not part of the cleaned public
repository.

The retained corpus in `tests/data/final_cleanup_benchmark.json` exercises
whole-transcript preservation, corrections, lists, technical paths, and prompt
injection as dictated content. Run it manually against a local
model with:

```powershell
.\build\core\oceanscribe-model-smoke.exe rewrite-model `
  --worker build/rewrite-worker/bin/oceanscribe-rewrite-worker.exe `
  --model C:/path/to/gemma-4-E2B-it-Q4_0.gguf `
  --json-report build/rewrite-gemma-q4-quality-report.json
```

Before enabling AI cleanup by default, expand and score the corpus across
German, English, mixed technical text, long dictations, and target-application
insertion scenarios.

#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(dirname "$SCRIPT_DIR")"

ctest --test-dir "$PROJECT_ROOT/build/core" --output-on-failure
"$PROJECT_ROOT/build/asr-worker/oceanscribe-asr-worker" --version
"$PROJECT_ROOT/build/rewrite-worker/bin/oceanscribe-rewrite-worker" --version

if [[ -n "${OCEANSCRIBE_ASR_MODEL:-}" && -n "${OCEANSCRIBE_REWRITE_MODEL:-}" ]]; then
  "$PROJECT_ROOT/build/core/oceanscribe-model-smoke" workers \
    --asr-worker "$PROJECT_ROOT/build/asr-worker/oceanscribe-asr-worker" \
    --rewrite-worker "$PROJECT_ROOT/build/rewrite-worker/bin/oceanscribe-rewrite-worker" \
    --asr-model "$OCEANSCRIBE_ASR_MODEL" \
    --rewrite-model "$OCEANSCRIBE_REWRITE_MODEL"
else
  echo "Model smoke test skipped. Set OCEANSCRIBE_ASR_MODEL and OCEANSCRIBE_REWRITE_MODEL to enable it."
fi

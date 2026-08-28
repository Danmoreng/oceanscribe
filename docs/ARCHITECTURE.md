# Architecture

OceanScribe consists of one desktop controller and two local worker processes.
Process isolation is a correctness boundary, not a network-service architecture.

```text
Desktop controller
  |-- stdin/stdout JSONL --> ASR worker
  |                         |-- miniaudio microphone capture
  |                         `-- NeMo-Speech.cpp SDK + NeMo GGML
  `-- stdin/stdout JSONL --> optional rewrite worker
                            `-- llama.cpp + llama GGML
```

## Process boundaries

NeMo-Speech.cpp and llama.cpp pin independent GGML revisions with overlapping
library names and evolving ABIs. Loading both inference runtimes into the UI
process would make correctness depend on loader behavior, link ordering, symbol
visibility, and backend compatibility.

Each runtime therefore has its own CMake build tree:

- NeMo-Speech.cpp is configured as a top-level project, installed as an SDK,
  and linked only by `oceanscribe-asr-worker` through its C ABI.
- llama.cpp is added only to the rewrite-worker project and linked statically
  into `oceanscribe-rewrite-worker`.
- `oceanscribe` links neither inference runtime.

Workers communicate through versioned JSON Lines on stdin/stdout. Logs go to
stderr. OceanScribe does not open a localhost port.

## Runtime ownership

The ASR worker owns microphone capture and emits cumulative transcript updates.
No audio crosses the process boundary or is persisted. The controller replaces
the visible interim hypothesis as NeMo revises it and retains finalized segments
when the user changes language during a dictation.

The rewrite worker owns one loaded GGUF model. It is optional and starts only
when the user enables `AI cleanup`. `Off` is the default and requires neither
the rewrite executable nor a rewrite model.

## Current cleanup flow

The current `0.1.0` controller does not rewrite live partial hypotheses. After
recording stops it sends the complete final transcript once through protocol v1.
The worker returns one grammar-constrained JSON result, restores protected
technical literals, and applies language-independent validation.

While cleanup is running the overlay shows a distinct post-recording animation.
Successful output is presented for review before insertion. Model load,
generation, validation, timeout, or worker errors preserve the complete raw ASR
transcript. The controller uses a 35-second process deadline and the worker uses
a 30-second generation deadline.

## Platform integration

The Windows host uses a tray application, a non-activating Direct3D 11/
DirectComposition overlay, direct Unicode input, and clipboard fallback. The
Linux host uses GLFW/OpenGL on X11, global X11 hotkeys, the local clipboard, and
XTEST paste. Wayland support is outside the current development slice.

# Implementation notes

This document records the current OceanScribe `0.1.0` implementation rather
than the sequence of earlier prototypes.

## Dependency and process architecture

| Dependency | Pin | Purpose |
|---|---|---|
| NeMo-Speech.cpp | `9bc876635af36df537d9bc6d3f57ad1b76e4f74a` | streaming ASR SDK |
| NeMo GGML | `c03b4e2bcece5134827881af90242086daf75be5` | private ASR runtime selected by NeMo |
| llama.cpp | `32176338a6c809095621fd8a9e1db7168d6f1d81` | local cleanup runtime and Jinja templates |
| miniaudio | `0.11.25` (`9634bedb...`) | microphone capture |
| Dear ImGui | `f1cc2ae...` | shared desktop UI |
| nlohmann/json | `v3.12.0` (`55f93686...`) | JSONL protocol |
| SentencePiece | `17d7580d6407802f85855d2cc9190634e2c95624` | NeMo compatibility dependency |

NeMo and llama.cpp use separate GGML revisions and are deliberately built in
separate process trees. NeMo is configured and installed as a standalone SDK;
the ASR worker links its C ABI. llama.cpp is statically linked only into the
rewrite worker. The desktop controller links neither runtime.

Optional CUDA builds apply NeMo's own pinned GGML patch series. This modifies
the nested `third_party/NeMo-Speech.cpp/ggml` working tree as an expected build
side effect; those generated submodule changes are not first-party source
changes and must not be committed.

On Linux, the selected SentencePiece revision is built into
`build/nemo-dependencies`. The dependency predates newer compilers' stricter
transitive-include behavior, so the build supplies `-include cstdint` without
editing vendored source. Windows uses the pinned vcpkg baseline.

## Controller and worker lifecycle

The ASR worker starts with the application and owns the default microphone.
The rewrite worker is optional: cleanup defaults to `Off`, starts on demand,
and can use a CPU/GPU setting independent of ASR. Changing one device restarts
only the affected worker, and a failed device choice is not persisted.

The controller displays cumulative Nemotron hypotheses during recording. After
ASR finalization it either completes with the raw transcript or sends the
complete transcript once to the rewrite worker. Cleanup output is presented for
review before insertion. Every cleanup failure falls open to the raw transcript.

## Cleanup runtime

The current cleanup candidate is `gemma-4-E2B-it-Q4_0.gguf`. OceanScribe uses
llama.cpp's canonical Jinja evaluator with the model-provided chat template,
thinking disabled, greedy decoding, and a one-field JSON grammar. Technical
literals are protected and restored, and language-independent structural checks
reject unsafe results.

During model startup the worker derives and evaluates the immutable prompt
prefix shared by final-cleanup requests. It keeps the primed sequence state and
reuses the longest exact token prefix on later requests. CPU generation uses
four threads; prompt batching uses llama.cpp's physical-core recommendation.

The worker generation limit is 30 seconds and the controller process limit is
35 seconds. AI cleanup remains opt-in while the Gemma quality corpus is still
being expanded.

## Platform UI and insertion

Windows uses Dear ImGui with Direct3D 11 and a transparent DirectComposition
swap chain. It keeps the overlay non-activating, tracks the latest external
target window, inserts Unicode directly when safe, and otherwise leaves the
result on the clipboard.

Linux/X11 uses GLFW/OpenGL for the same Dear ImGui surface. A separate X11
control connection owns global hotkeys, focus tracking, clipboard selection,
and XTEST paste. There is no tray icon or Wayland implementation yet;
`Ctrl+Alt+Q` exits the background process.

Both platforms share settings for language, cleanup, theme, overlay geometry,
recording shortcut, and independent compute devices. The overlay uses live
microphone spectrum data while recording and a separate deterministic animation
while final cleanup is running.

The complete ImGui overlay layout, animation state, language menu, and settings
actions are shared. Platform hosts only own native windows, focus and hotkey
integration, text insertion, DPI handling, and the OpenGL or Direct3D texture
used by the shared overlay view.

## Validation

The repository provides unit and integration coverage for JSONL framing,
settings, final transcript assembly, audio spectrum calculation, cleanup validation,
worker process coordination, and Windows text insertion. Real microphone and
model-quality evaluation remain manual development checks because they depend
on local hardware and downloaded model artifacts.

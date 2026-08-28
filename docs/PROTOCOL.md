# Worker JSONL protocol

OceanScribe workers use versioned UTF-8 JSON Lines over stdin/stdout. Protocol
version `1` covers worker lifecycle, ASR, and the final whole-transcript cleanup
used by the desktop controller.

## Common rules

- One JSON object per line, with a maximum line size of 1 MiB.
- Every message has a supported integer `v` and a non-empty `type`.
- Commands have a unique `id`.
- Worker events have a monotonically increasing `seq`.
- Standard output contains protocol data only; diagnostics use standard error.
- Unknown fields are ignored and unknown command types are rejected.

Common lifecycle commands:

```json
{"v":1,"type":"ping","id":"request-1"}
{"v":1,"type":"shutdown","id":"request-2"}
```

## ASR worker

Start the worker with:

```text
oceanscribe-asr-worker --stdio --model MODEL.gguf --protocol-version 1
```

Commands:

```json
{"v":1,"type":"start","id":"request-3","sessionId":"session-1","language":"auto"}
{"v":1,"type":"stop","id":"request-4","sessionId":"session-1"}
{"v":1,"type":"cancel","id":"request-5","sessionId":"session-1"}
```

Important events:

```json
{"v":1,"type":"ready","seq":2,"engine":"nemo-speech.cpp"}
{"v":1,"type":"recording_started","seq":4,"sessionId":"session-1"}
{"v":1,"type":"audio_level","seq":5,"sessionId":"session-1","rms":0.08,"peak":0.31}
{"v":1,"type":"transcript_update","seq":6,"sessionId":"session-1","text":"Hallo"}
{"v":1,"type":"recording_finalized","seq":7,"sessionId":"session-1","text":"Hallo"}
```

NeMo interim hypotheses are cumulative and may be revised. A
`transcript_update` replaces the current visible hypothesis. `audio_level` is
emitted approximately every 50 ms from actual microphone samples.

## Rewrite worker

The desktop controller starts the worker with protocol version `1`:

```text
oceanscribe-rewrite-worker --stdio --model MODEL.gguf --protocol-version 1
```

After ASR finalization, the controller sends one complete transcript:

```json
{"v":1,"type":"rewrite","id":"request-6","requestId":"rewrite-1","sessionId":"dictation-1","language":"de-DE","text":"Ich will äh das Modell ändern."}
```

Successful result:

```json
{"v":1,"type":"rewrite_completed","seq":4,"id":"request-6","requestId":"rewrite-1","text":"Ich will das Modell ändern."}
```

The worker uses grammar-constrained JSON generation internally, restores
protected technical literals, and validates the result before emitting the
decoded `text`. Failures are returned as recoverable protocol errors so the
controller can retain the complete raw transcript. Dictated text fields are
JSON-escaped data, not model instructions.

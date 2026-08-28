# Pipeline debugger

The Windows tray menu exposes **Pipeline debugger...** for inspecting the
current ASR and optional final-cleanup path. This is diagnostic UI only: its
contents stay in process memory, reset when a new dictation starts, and are
never persisted.

The four panes show:

1. the latest exact Nemotron partial or final hypothesis;
2. the complete version-1 rewrite request JSON and its status;
3. the worker response and controller decision;
4. the effective text displayed by the app and used for insertion.

The current request and last completed response are stored separately. **Copy
complete snapshot** copies all four panes for a bug report. Closing the window
only hides it and does not affect recording or cleanup.

OceanScribe dispatches at most one cleanup request after ASR finalization. The
request contains the complete final transcript; there is no live rewrite
scheduler in the current controller. The worker has a 30-second generation
budget and the controller a 35-second process deadline. Empty output, timeout,
validation failure, or worker error preserves the complete raw transcript.

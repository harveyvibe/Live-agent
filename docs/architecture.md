# Live Agent architecture

## Desktop

`src/ui/app.cpp` owns the Windows message loop, tray icon, settings and the single voice shortcut.
`VoiceBar` manages the microphone, session and turn cancellation. The tray remains available after a conversation ends.
The instance mutex, focus message, autostart entry and executable belong to Live Agent. The internal C++ namespace and CMake target prefix remain `templlm` for source compatibility.

## Speech and model requests

1. `win32/audio_io` keeps the microphone open for the whole session. A thread with audio priority takes the raw signal, so a busy CPU does not tear holes into it. The sidecar's voice activity model decides what is speech, and the endpointer distinguishes a short pause from a completed turn. `EchoGuard` keeps the loudspeakers from interrupting the reply.
2. `win32/voice_sidecar` locates the Python environment beside `voice/server.py` and starts the loopback service on demand. Local live mode uses Zipformer and Parakeet for recognition, VieNeu for Vietnamese speech and Piper for English.
3. `win32/voice_turn` transcribes speech, streams the model reply and queues spoken sentences. The playback gate keeps speculative replies silent until the user finishes speaking.
4. `ui/voice_bar` tries the configured live model through Ollama. The fallback uses the selected Ollama, Antigravity or OpenAI-compatible provider. The app can discover local SKILL.md files under the configured skills directory.
5. When sharing is enabled, `win32/screen_share` keeps the latest frame in memory, `screen_text` reads the active window and `pointer_target` resolves the item under the cursor. For a question about a picture under the cursor, the live model gets that part of the screen and the words in it instead of the window text. Stopping sharing clears the frame.

## Local state

Settings and diagnostic logs live under `%APPDATA%\com.liveagent.app`. Windows Credential Manager stores `LiveAgent/VoiceApiKey` and `LiveAgent/OpenAiApiKey`. The Python environment and models live under `voice/.venv` and `voice/models` and are excluded from source control and release archives.

CTest covers protocol, settings, speech, turn cancellation and Windows integration. The Python suite exercises the service independently. The optional `voice_latency` CMake target requires a running speech server and Ollama.

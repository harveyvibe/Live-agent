# Live Agent changelog

## Unreleased

- Capture the microphone on a priority thread, so speech no longer has holes while the CPU is busy.
- Find speech with the Silero voice activity model instead of loudness, and use it to interrupt a reply by talking.
- Answer questions about a picture under the pointer from the picture.
- Speak Vietnamese with VieNeu-TTS in live mode.

## v0.1.0

- Split voice conversations and opt-in screen sharing from TempLLM v0.12.4 into a standalone Windows app with its own hotkey, settings, credentials and installer.

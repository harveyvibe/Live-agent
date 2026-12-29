# Changelog

## v0.9.0

- Chat now runs through the Antigravity CLI (`agy acp`), default model `gemini-helium-medium`. The process stays warm between turns and falls back to another signed-in account when one fails.
- Selected text, captures and attachments are sent to Google in this mode. Ollama remains available under Settings > General > Backend.
- The CLI agent has no file or shell tools; only web search, when enabled.

## v0.8.0

- Renamed the app from Snippet to TempLLM. Settings are copied from `%APPDATA%\com.snippet.app` on first run.
- Popup reduced to the chat: removed the New, Capture, Settings, close, Explain, Summarize, Refine, Research, Copy, Replace and Retry buttons. `Esc` closes it; hotkeys and the tray menu are unchanged.
- Popup is translucent (`appearance.opacity`, default 85).

## v0.7.0

- Complete native C++20 rewrite of [zavayu/snippet](https://github.com/zavayu/snippet) for Windows with zero Node.js, WebView2, or Rust runtime dependencies.
- Added modular architecture:
  - `snippet_core`: cross-platform C++20 domain library (prompts, settings, appearance, conversations, attachments, You.com MCP/REST research, SSRF-safe HTML-to-Markdown webpage reader, bounded agent loop, Ollama NDJSON/OCR protocol, Markdown parser, popup positioning, timing trace).
  - `snippet_win32`: native Windows platform layer (WinHTTP streaming with cancellation & DNS validation, Credential Manager, UIA/IAccessible/Clipboard selection capture & one-use replacement, GDI+ screen/region/window capture, Windows OCR bridge, autostart, single-instance guard, global hotkeys).
  - `snippet_ui`: native DWM-themed Win32 popup, RichEdit 4.1 Markdown viewer, system tray icon, region capture overlay, window picker, and tabbed settings dialog.
- Added headless CLI flags `--version` and `--smoke-test` for CI verification.
- Added full CI/CD pipeline:
  - CMake + CMakePresets (`windows-mingw-release/debug`, `windows-msvc-release/debug`, `linux-core-asan`).
  - `doctest` unit and Win32 loopback HTTP integration tests via CTest.
  - `.github/workflows/ci.yml` (formatting, cppcheck, Linux ASan/UBSan, Windows MSVC Debug/Release, Windows MinGW UCRT64).
  - `.github/workflows/release.yml` (portable ZIP, NSIS setup installer, SHA256SUMS, GitHub Release publishing).
  - `scripts/ci.ps1` local reproducible CI runner.

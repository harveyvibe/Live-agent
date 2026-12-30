# Live Agent

Live Agent is a native Windows voice assistant for Vietnamese and English conversations.
Speak to the floating bar, interrupt a reply, or share your screen for a question about the active window.
For text chat, selected text, attachments and screenshots, use [TempLLM](https://github.com/harveyvibe/tmp-LLM).

## Run on Windows 10 or 11

1. Extract the portable ZIP or install Live Agent. For a source checkout, build the app first.
2. Install Python 3.10+ and [Ollama](https://ollama.com). In PowerShell, run these commands from the extracted folder, installation directory or source checkout.

~~~powershell
powershell -ExecutionPolicy Bypass -File scripts\setup-voice.ps1
ollama pull gemma4:e2b-it-qat
~~~

3. Launch `LiveAgent.exe` and review **General** and **Voice** before saving. The first voice session downloads missing speech models. Use **Settings** in the tray menu to change the backend later.
4. Press **Ctrl+Alt+V** or choose **Voice Chat** from the tray. Speak, then pause for an answer. Press the shortcut again to interrupt. With the bar focused, **S** switches screen sharing on or off and **Esc** ends the session. Use `--background` to start in the tray.

## Privacy and configuration

Screen sharing starts off. When enabled, the assistant can send window text, the pointer target and a screenshot to the selected model. Live mode tries the local Ollama model first. If it cannot load, the app can fall back to the backend selected in General, initially Antigravity CLI. Choose a local Ollama backend there too if you want to keep requests local. Remote speech endpoints receive audio or reply text.

Live Agent uses its own `%APPDATA%\com.liveagent.app\settings.json`, `skills` folder, startup entry and Windows Credential Manager keys. It does not import TempLLM credentials. Both apps can run together. Exit a pre-split TempLLM build first if it still owns **Ctrl+Alt+V**.

The local speech server uses `http://127.0.0.1:31700/v1`. Set `VOICE_PORT` before first launch to override the default. Saved STT and TTS URLs take precedence. See the [voice setup guide](voice/README.md) for alternative engines and the [architecture notes](docs/architecture.md) for implementation details.

## Build and test

For the optional Pipecat experiment, see the [Windows replay guide](experiments/voicebench/README.md) and [laptop results](experiments/voicebench/RESULTS.md). It uses a separate Python environment and leaves the app's voice settings unchanged.

Use CMake, Ninja and MinGW-w64 UCRT64 with clang-format. A Visual Studio x64 tools prompt can use the `windows-msvc-release` preset instead.

~~~powershell
powershell -ExecutionPolicy Bypass -File scripts\ci.ps1 -Preset windows-mingw-release
.\voice\.venv\Scripts\python.exe -m unittest discover -s voice
.\build\windows-mingw-release\LiveAgent.exe
~~~

The Windows verification script checks formatting, prompts, the build, CTest, headless startup and the portable ZIP in `dist`. The ZIP includes the speech server and its setup script. Python packages and model weights stay on your computer.

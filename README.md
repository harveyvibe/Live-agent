<img src="assets/icon.svg" width="64" height="64" alt="Snippet icon">

# Snippet (Native C++20 Rewrite)

Bản viết lại hoàn toàn bằng **C++20 native cho Windows** của [zavayu/snippet](https://github.com/zavayu/snippet) — không cần Node.js, WebView2 hay Rust runtime. Snippet kết nối với máy chủ Ollama cục bộ để giải thích, tóm tắt, tinh chỉnh văn bản được chọn, đọc ảnh chụp màn hình/vùng chọn bằng OCR, đính kèm tệp và nghiên cứu web an toàn ngay trong cửa sổ popup nhẹ của Win32.

A complete **native C++20 Windows rewrite** of [zavayu/snippet](https://github.com/zavayu/snippet) with zero Node.js, WebView2, or Rust runtime dependencies. Snippet connects to a local Ollama server to explain, summarize, and refine selected text, run OCR on screen/region/window captures, inspect attached files, and perform SSRF-safe web research from a lightweight DWM-themed Win32 popup.

---

## Feature Parity Matrix / Ma trận tính năng

| Area / Nhóm | Capabilities / Tính năng | Status |
| --- | --- | --- |
| **Popup & Quick Actions** | Win32 popup with DWM dark/light theme, RichEdit 4.1 Markdown rendering, streaming responses, Explain / Summarize / Refine / Custom / Research intents | Implemented |
| **Text Capture & Replacement** | Selection capture (UIA / IAccessible / Clipboard fallback) and one-use selection replacement | Implemented |
| **Screen & Region Capture** | Full-screen, region overlay, and window picker capture via GDI+ | Implemented |
| **OCR** | Windows OCR bridge (default) and Ollama vision OCR (`glm-ocr:latest`) with repetition loop guard | Implemented |
| **Multi-turn Chat & Files** | Bounded conversation history (24 turns / 24 KB) and attached text files (up to 5 files, 512 KB each, 2 MB total) | Implemented |
| **Web Research & Reader** | You.com free MCP / keyed REST search + SSRF-safe DNS-pinned HTML-to-Markdown webpage reader | Implemented |
| **Agent Tool Loop** | Bounded tool calling (`web_search`, `read_webpage`, `read_attached_file`, max 12 steps) | Implemented |
| **Prompt Templates** | 17 embedded Markdown prompt templates under `prompts/` compiled into `embedded_prompts.hpp` | Implemented |
| **Security & Persistence** | Atomic `settings.json` writes; You.com API key stored only in Windows Credential Manager (`Snippet/You.com`) | Implemented |
| **Desktop Integration** | System tray icon, configurable global hotkeys, single-instance guard, optional sign-in autostart | Implemented |
| **CLI & CI Verification** | Headless `--version` and `--smoke-test` flags, `doctest` suites, ASan/UBSan on Linux, NSIS & portable ZIP | Implemented |

---

## Default Keyboard Shortcuts / Phím tắt mặc định

All shortcuts can be customized or cleared (disabled) in Settings (`src/core/settings.hpp`).

| Action / Tác vụ | Default Shortcut |
| --- | --- |
| Open popup / Mở cửa sổ popup | `Ctrl+Shift+Space` |
| Summarize / Tóm tắt văn bản chọn | `Ctrl+Shift+S` |
| Explain / Giải thích văn bản chọn | `Ctrl+Shift+E` |
| Refine / Tinh chỉnh văn bản chọn | `Ctrl+Shift+R` |
| Capture screen / Chụp toàn màn hình | `Ctrl+Shift+I` |
| Capture region / Chụp vùng chọn | `Ctrl+Shift+G` |

---

## Requirements / Yêu cầu

### Runtime
- **Windows 10 / 11 (x64)** (`_WIN32_WINNT=0x0A00`).
- **[Ollama](https://ollama.com)** running locally (default: `http://localhost:11434`). You can override the selected model via the `SNIPPET_OLLAMA_MODEL` environment variable.
- *(Optional)* **You.com API key** for keyed REST search (`https://ydc-index.io/v1/search`), stored securely in Windows Credential Manager. Without a key, Snippet uses the free You.com MCP endpoint (`https://api.you.com/mcp?profile=free`).

### Build Tools
- **CMake 3.20+** and **Ninja**
- **MinGW-w64 UCRT64** (recommended default: `C:\msys64\ucrt64\bin`) **or** **MSVC x64** (Visual Studio Build Tools / VS 2022)
- *(Optional)* **NSIS 3** (`makensis`) for building the per-user setup installer (`packaging/installer.nsi`)
- *(Optional)* **clang-format** and **cppcheck** for formatting and static analysis

---

## Build, Run & Test / Biên dịch, chạy và kiểm thử

### MinGW-w64 UCRT64 (Windows)

Make sure MSYS2 UCRT64 is ahead of any legacy 32-bit MinGW on `PATH`:

```powershell
$env:PATH = "C:\msys64\ucrt64\bin;$env:PATH"
cmake --preset windows-mingw-release
cmake --build --preset windows-mingw-release
ctest --preset windows-mingw-release --output-on-failure
```

Use `windows-mingw-debug` for debug builds (`SNIPPET_WARNINGS_AS_ERRORS=OFF`).

### MSVC x64 (Windows)

Run from a **x64 Native Tools Command Prompt** (or after invoking `ilammy/msvc-dev-cmd`):

```powershell
cmake --preset windows-msvc-release
cmake --build --preset windows-msvc-release
ctest --preset windows-msvc-release --output-on-failure
```

Use `windows-msvc-debug` for debug builds.

### Running & Smoke Checks

```powershell
# Launch the desktop tray app
.\build\windows-mingw-release\snippet.exe

# Headless verification
.\build\windows-mingw-release\snippet.exe --version
.\build\windows-mingw-release\snippet.exe --smoke-test
```

### Linux Core + Sanitizers (ASan + UBSan)

The platform-independent `snippet_core` library and unit tests build and run on Linux with AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake --preset linux-core-asan
cmake --build --preset linux-core-asan --target snippet_core_tests
ctest --preset linux-core-asan --output-on-failure
```

---

## CI/CD Pipeline / Quy trình CI/CD

### Local Reproducible CI (`scripts/ci.ps1`)

Runs 6 stages with timing and colored status output (auto-prepends `C:\msys64\ucrt64\bin` for `windows-mingw*` presets):

1. Format check (`clang-format --dry-run --Werror`)
2. Prompt (17 files) & `VERSION` / `CHANGELOG.md` consistency check
3. CMake configure + build
4. CTest full suite
5. Headless smoke checks (`--version`, `--smoke-test`)
6. Portable ZIP packaging (`dist/Snippet-v<VERSION>-win64-portable.zip` + `dist/SHA256SUMS.txt`)

```powershell
powershell -ExecutionPolicy Bypass -File scripts\ci.ps1
powershell -ExecutionPolicy Bypass -File scripts\ci.ps1 -Preset windows-msvc-release -SkipFormat
```

### GitHub Actions

- **[`.github/workflows/ci.yml`](.github/workflows/ci.yml)**: Runs on push (`main`/`master`), pull requests, and manual dispatch:
  - `lint-and-format` (Ubuntu: `clang-format`, `VERSION` semver, 17 prompt files, `cppcheck` on `src/core/`)
  - `core-tests-sanitizers` (Ubuntu: `linux-core-asan`)
  - `build-windows-msvc` (Windows matrix: `debug`, `release`; uploads release `snippet.exe` artifact)
  - `build-windows-mingw` (Windows MSYS2 UCRT64: `windows-mingw-release`)
- **[`.github/workflows/release.yml`](.github/workflows/release.yml)**: Runs on `v*` tags (and manual dispatch):
  - Validates tag matches `VERSION` and `CHANGELOG.md` contains `## v<VERSION>`
  - Builds, tests, and smoke-checks `windows-msvc-release`
  - Packages `Snippet-v<VERSION>-win64-portable.zip`, builds `Snippet-v<VERSION>-win64-setup.exe` via NSIS (`packaging/installer.nsi`), generates `SHA256SUMS.txt`, and publishes a GitHub Release

---

## Architecture / Kiến trúc

Snippet is organized into three strict layers: cross-platform core logic (`snippet_core`), the native Windows platform adapter (`snippet_win32`), and the lightweight Win32 UI (`src/ui/` compiled into `snippet.exe`).

See **[`docs/architecture.md`](docs/architecture.md)** for the dependency diagram, full module breakdown, SSRF/credential security notes, and CI/CD details.

---

## Documentation & License

- Architecture: [`docs/architecture.md`](docs/architecture.md)
- Changelog: [`CHANGELOG.md`](CHANGELOG.md)
- License: [MIT](LICENSE)

#include "win32/windows_ocr.hpp"

#include "core/utf8.hpp"

#include "win32/win_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <vector>

namespace templlm::win32 {
namespace {

struct TempFileGuard {
  std::filesystem::path path;
  ~TempFileGuard() {
    if (!path.empty()) {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
  }
};

std::filesystem::path make_temp_png_path() {
  wchar_t dir[MAX_PATH]{};
  GetTempPathW(MAX_PATH, dir);
  const DWORD pid = GetCurrentProcessId();
  const ULONGLONG tick = GetTickCount64();
  return std::filesystem::path(dir) /
         (L"templlm-ocr-" + std::to_wstring(pid) + L"-" + std::to_wstring(tick) + L".png");
}

} // namespace

core::Result<BgraImage> prepare_ocr_image(const BgraImage& src, std::uint32_t max_dimension) {
  if (src.width == 0 || src.height == 0 ||
      src.pixels.size() != static_cast<std::size_t>(src.width) * src.height * 4) {
    return core::Result<BgraImage>::err("Invalid image buffer for OCR.");
  }

  const std::uint32_t edge = std::max(src.width, src.height);
  const double scale =
      std::min(static_cast<double>(max_dimension) / static_cast<double>(edge), 1.5);
  const std::uint32_t scaled_w =
      std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(src.width * scale)));
  const std::uint32_t scaled_h =
      std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(src.height * scale)));

  auto resized_res = resize_bgra(src, scaled_w, scaled_h);
  if (!resized_res)
    return resized_res;
  const BgraImage& resized = resized_res.value();

  const std::uint32_t out_w = std::min(std::max<std::uint32_t>(scaled_w, 80), max_dimension);
  const std::uint32_t out_h = std::min(std::max<std::uint32_t>(scaled_h, 80), max_dimension);
  if (out_w == scaled_w && out_h == scaled_h) {
    return core::Result<BgraImage>::ok(resized);
  }

  BgraImage out;
  out.width = out_w;
  out.height = out_h;
  out.pixels.resize(static_cast<std::size_t>(out_w) * out_h * 4);

  const std::uint8_t bg_b = resized.pixels[0];
  const std::uint8_t bg_g = resized.pixels[1];
  const std::uint8_t bg_r = resized.pixels[2];
  for (std::size_t i = 0; i < out.pixels.size(); i += 4) {
    out.pixels[i] = bg_b;
    out.pixels[i + 1] = bg_g;
    out.pixels[i + 2] = bg_r;
    out.pixels[i + 3] = 255;
  }

  const std::uint32_t off_x = (out_w - scaled_w) / 2;
  const std::uint32_t off_y = (out_h - scaled_h) / 2;
  const std::size_t src_stride = static_cast<std::size_t>(scaled_w) * 4;
  const std::size_t dst_stride = static_cast<std::size_t>(out_w) * 4;
  for (std::uint32_t y = 0; y < scaled_h; ++y) {
    std::memcpy(out.pixels.data() + static_cast<std::size_t>(off_y + y) * dst_stride +
                    static_cast<std::size_t>(off_x) * 4,
                resized.pixels.data() + static_cast<std::size_t>(y) * src_stride, src_stride);
  }

  return core::Result<BgraImage>::ok(std::move(out));
}

core::Result<std::string, core::ProviderError>
recognize_windows_ocr(const BgraImage& image, const core::CancellationToken& cancellation) {
  if (cancellation.is_cancelled()) {
    return core::Result<std::string, core::ProviderError>::err(core::ProviderError::cancelled());
  }

  auto prep_res = prepare_ocr_image(image, 2048);
  if (!prep_res) {
    return core::Result<std::string, core::ProviderError>::err(
        core::ProviderError::request_failed(prep_res.error()));
  }

  auto png_res = encode_png_bytes(prep_res.value());
  if (!png_res) {
    return core::Result<std::string, core::ProviderError>::err(
        core::ProviderError::request_failed(png_res.error()));
  }

  TempFileGuard tmp{make_temp_png_path()};
  {
    std::ofstream out(tmp.path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out) {
      return core::Result<std::string, core::ProviderError>::err(
          core::ProviderError::request_failed("Could not create temporary OCR image file."));
    }
    out.write(reinterpret_cast<const char*>(png_res.value().data()),
              static_cast<std::streamsize>(png_res.value().size()));
  }

  // Self-contained PowerShell WinRT Windows.Media.Ocr runner (zero extra dependencies, works on
  // both MSVC and MinGW-w64 builds on Windows 10/11).
  const std::string img_utf8 = wide_to_utf8(tmp.path.wstring());
  std::string escaped_path;
  for (char c : img_utf8) {
    if (c == '\'') {
      escaped_path.append("''");
    } else {
      escaped_path.push_back(c);
    }
  }

  const std::string script =
      "[Console]::OutputEncoding = [System.Text.Encoding]::UTF8; "
      "Add-Type -AssemblyName System.Runtime.WindowsRuntime; "
      "$null = [Windows.Storage.StorageFile,Windows.Storage,ContentType=WindowsRuntime]; "
      "$null = "
      "[Windows.Graphics.Imaging.BitmapDecoder,Windows.Graphics.Imaging,ContentType=WindowsRuntime]"
      "; "
      "$null = [Windows.Media.Ocr.OcrEngine,Windows.Foundation,ContentType=WindowsRuntime]; "
      "$asTaskGeneric = ([System.WindowsRuntimeSystemExtensions].GetMethods() | "
      "  Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and "
      "  $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]; "
      "function Await($op, $type) { $t = $asTaskGeneric.MakeGenericMethod($type).Invoke($null, "
      "@($op)); $t.Wait(); return $t.Result }; "
      "$file = Await ([Windows.Storage.StorageFile]::GetFileFromPathAsync('" +
      escaped_path +
      "')) ([Windows.Storage.StorageFile]); "
      "$stream = Await ($file.OpenAsync([Windows.Storage.FileAccessMode]::Read)) "
      "([Windows.Storage.Streams.IRandomAccessStream]); "
      "$decoder = Await ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($stream)) "
      "([Windows.Graphics.Imaging.BitmapDecoder]); "
      "$bitmap = Await ($decoder.GetSoftwareBitmapAsync()) "
      "([Windows.Graphics.Imaging.SoftwareBitmap]); "
      "$engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages(); "
      "if (-not $engine) { $langs = [Windows.Media.Ocr.OcrEngine]::AvailableRecognizerLanguages; "
      "  if ($langs.Count -gt 0) { $engine = "
      "[Windows.Media.Ocr.OcrEngine]::TryCreateFromLanguage($langs[0]) } }; "
      "if (-not $engine) { [Console]::Error.WriteLine('NO_OCR_LANG'); exit 3 }; "
      "$ocr = Await ($engine.RecognizeAsync($bitmap)) ([Windows.Media.Ocr.OcrResult]); "
      "foreach ($line in $ocr.Lines) { [Console]::WriteLine($line.Text) }; "
      "$stream.Dispose();";

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE stdout_read = nullptr, stdout_write = nullptr;
  HANDLE stderr_read = nullptr, stderr_write = nullptr;
  if (!CreatePipe(&stdout_read, &stdout_write, &sa, 0) ||
      !CreatePipe(&stderr_read, &stderr_write, &sa, 0)) {
    if (stdout_read)
      CloseHandle(stdout_read);
    if (stdout_write)
      CloseHandle(stdout_write);
    if (stderr_read)
      CloseHandle(stderr_read);
    if (stderr_write)
      CloseHandle(stderr_write);
    return core::Result<std::string, core::ProviderError>::err(
        core::ProviderError::request_failed("Could not create pipes for Windows OCR."));
  }
  SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(stderr_read, HANDLE_FLAG_INHERIT, 0);

  std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden "
                     L"-ExecutionPolicy Bypass -Command \"" +
                     utf8_to_wide(script) + L"\"";

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdOutput = stdout_write;
  si.hStdError = stderr_write;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION pi{};
  const BOOL spawned = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                      nullptr, nullptr, &si, &pi);
  CloseHandle(stdout_write);
  CloseHandle(stderr_write);

  if (!spawned) {
    CloseHandle(stdout_read);
    CloseHandle(stderr_read);
    return core::Result<std::string, core::ProviderError>::err(core::ProviderError::request_failed(
        "Windows OCR could not start. Choose Ollama in Settings > Context > Screen capture."));
  }

  struct ProcessCancelGuard {
    std::mutex mutex;
    HANDLE handle = nullptr;
    void terminate() {
      std::lock_guard<std::mutex> lock(mutex);
      if (handle != nullptr)
        TerminateProcess(handle, 1);
    }
    void close() {
      HANDLE h = nullptr;
      {
        std::lock_guard<std::mutex> lock(mutex);
        h = handle;
        handle = nullptr;
      }
      if (h != nullptr)
        CloseHandle(h);
    }
    ~ProcessCancelGuard() { close(); }
  };
  auto proc_guard = std::make_shared<ProcessCancelGuard>();
  proc_guard->handle = pi.hProcess;
  cancellation.on_cancel([proc_guard]() { proc_guard->terminate(); });

  auto read_all = [](HANDLE pipe) -> std::string {
    std::string data;
    char buf[4096];
    DWORD read = 0;
    while (ReadFile(pipe, buf, sizeof(buf), &read, nullptr) && read > 0) {
      data.append(buf, read);
    }
    return data;
  };

  std::string out_text = read_all(stdout_read);
  std::string err_text = read_all(stderr_read);
  CloseHandle(stdout_read);
  CloseHandle(stderr_read);

  WaitForSingleObject(pi.hProcess, 15000);
  DWORD exit_code = 1;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  proc_guard->close();

  if (cancellation.is_cancelled()) {
    return core::Result<std::string, core::ProviderError>::err(core::ProviderError::cancelled());
  }

  if (exit_code == 3 || err_text.find("NO_OCR_LANG") != std::string::npos) {
    return core::Result<std::string, core::ProviderError>::err(core::ProviderError::request_failed(
        "Windows OCR has no recognizer for your preferred languages. Install an OCR language pack "
        "in Windows Settings > Time & language > Language & region, or choose Ollama in Settings > "
        "Context > Screen capture."));
  }
  if (exit_code != 0) {
    return core::Result<std::string, core::ProviderError>::err(core::ProviderError::request_failed(
        "Windows OCR could not read this capture. Try again or choose Ollama OCR in Settings."));
  }

  return core::Result<std::string, core::ProviderError>::ok(
      std::string(core::utf8::trim_ascii(core::utf8::normalize_lf(out_text))));
}

} // namespace templlm::win32

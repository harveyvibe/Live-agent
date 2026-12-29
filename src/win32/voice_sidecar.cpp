#include "win32/voice_sidecar.hpp"

#include "core/url.hpp"

#include "win32/winhttp_client.hpp"

#include <algorithm>
#include <chrono>

namespace templlm::win32 {
namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kHealthTimeoutMs = 2000;
constexpr auto kStartupTimeout = std::chrono::seconds(60);
constexpr auto kPollInterval = std::chrono::milliseconds(200);
constexpr DWORD kWaitSliceMs = 20;

void close_handle(HANDLE& handle) noexcept {
  if (handle != nullptr) {
    CloseHandle(handle);
    handle = nullptr;
  }
}

[[nodiscard]] std::wstring quoted(const fs::path& path) {
  return L"\"" + path.wstring() + L"\"";
}

[[nodiscard]] bool is_existing_file(const fs::path& path) {
  if (path.empty()) {
    return false;
  }
  std::error_code ec;
  return fs::exists(path, ec) && fs::is_regular_file(path, ec);
}

[[nodiscard]] std::optional<fs::path> search_path_exe(const std::wstring& name) {
  if (name.empty()) {
    return std::nullopt;
  }
  const DWORD needed = SearchPathW(nullptr, name.c_str(), L".exe", 0, nullptr, nullptr);
  if (needed == 0) {
    return std::nullopt;
  }
  std::wstring buf(static_cast<std::size_t>(needed) + 1, L'\0');
  const DWORD written = SearchPathW(nullptr, name.c_str(), L".exe", static_cast<DWORD>(buf.size()),
                                    buf.data(), nullptr);
  if (written == 0) {
    return std::nullopt;
  }
  buf.resize(written);
  return fs::path(buf);
}

[[nodiscard]] core::Result<fs::path> locate_script(const fs::path& configured_path) {
  using Res = core::Result<fs::path>;
  if (!configured_path.empty()) {
    if (is_existing_file(configured_path)) {
      return Res::ok(configured_path);
    }
    return Res::err(
        "Configured voice server script not found: " + wide_to_utf8(configured_path.wstring()) +
        ". Run scripts/setup-voice.ps1 to install the local voice sidecar.");
  }

  // 1. Walk up from the running executable directory (covers installed and build tree layouts).
  const fs::path exe = executable_path();
  if (!exe.empty()) {
    fs::path dir = exe.parent_path();
    for (int depth = 0; depth < 6 && !dir.empty(); ++depth) {
      const fs::path candidate = dir / L"voice" / L"server.py";
      if (is_existing_file(candidate)) {
        return Res::ok(candidate);
      }
      const fs::path parent = dir.parent_path();
      if (parent == dir) {
        break;
      }
      dir = parent;
    }
  }

  // 2. Current working directory.
  std::error_code ec;
  const fs::path cwd = fs::current_path(ec);
  if (!ec && !cwd.empty()) {
    const fs::path candidate = cwd / L"voice" / L"server.py";
    if (is_existing_file(candidate)) {
      return Res::ok(candidate);
    }
  }

  // 3. %APPDATA%\LiveAgent\voice\server.py and app_config_dir()\voice\server.py.
  const std::string appdata = get_env_utf8("APPDATA");
  if (!appdata.empty()) {
    const fs::path candidate =
        fs::path(utf8_to_wide(appdata)) / L"LiveAgent" / L"voice" / L"server.py";
    if (is_existing_file(candidate)) {
      return Res::ok(candidate);
    }
  }

  const fs::path config_candidate = app_config_dir() / L"voice" / L"server.py";
  if (is_existing_file(config_candidate)) {
    return Res::ok(config_candidate);
  }

  return Res::err("Voice server script (voice/server.py) not found. Run scripts/setup-voice.ps1 "
                  "to set up the local voice sidecar.");
}

[[nodiscard]] core::Result<fs::path> locate_python(const std::string& configured_python,
                                                   const fs::path& script_path) {
  using Res = core::Result<fs::path>;

  if (!configured_python.empty()) {
    const std::wstring wpy = utf8_to_wide(configured_python);
    const fs::path py_path(wpy);
    if (py_path.has_parent_path()) {
      if (is_existing_file(py_path)) {
        return Res::ok(py_path);
      }
      return Res::err("Configured Python executable not found: " + configured_python +
                      ". Run scripts/setup-voice.ps1 to set up the voice environment.");
    }
    if (auto found = search_path_exe(wpy); found.has_value()) {
      return Res::ok(*found);
    }
    return Res::err("Configured Python executable '" + configured_python +
                    "' was not found on PATH. Run scripts/setup-voice.ps1 to set up the voice "
                    "environment.");
  }

  const fs::path venv_python = script_path.parent_path() / L".venv" / L"Scripts" / L"python.exe";
  if (is_existing_file(venv_python)) {
    return Res::ok(venv_python);
  }

  if (auto path_python = search_path_exe(L"python.exe"); path_python.has_value()) {
    return Res::ok(*path_python);
  }

  return Res::err("Python executable not found for local voice sidecar. Run "
                  "scripts/setup-voice.ps1 to create the voice virtual environment.");
}

[[nodiscard]] bool check_health(WinHttpClient& http, const std::string& health_url,
                                bool disable_proxy, const core::CancellationToken& cancel) {
  core::HttpRequest req;
  req.method = "GET";
  req.url = health_url;
  req.connect_timeout_ms = kHealthTimeoutMs;
  req.timeout_ms = kHealthTimeoutMs;
  req.follow_redirects = false;
  req.disable_proxy = disable_proxy;
  auto resp = http.send(req, cancel);
  return resp.is_ok() && resp.value().status_code == 200;
}

} // namespace

VoiceSidecar::~VoiceSidecar() {
  stop();
}

bool VoiceSidecar::is_local_url(std::string_view url) {
  auto parsed = core::url::parse_http_url(url);
  if (!parsed) {
    return false;
  }
  const auto& u = parsed.value();
  return u.scheme == "http" && (u.host == "127.0.0.1" || u.host == "localhost");
}

std::optional<std::uint16_t> VoiceSidecar::extract_local_port(std::string_view url) {
  auto parsed = core::url::parse_http_url(url);
  if (!parsed) {
    return std::nullopt;
  }
  const auto& u = parsed.value();
  if (u.scheme != "http" || (u.host != "127.0.0.1" && u.host != "localhost")) {
    return std::nullopt;
  }
  return u.effective_port();
}

bool VoiceSidecar::is_running() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return process_ != nullptr && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
}

void VoiceSidecar::stop() {
  stop_requested_.store(true, std::memory_order_release);
  std::lock_guard<std::mutex> lock(mutex_);
  if (process_ != nullptr) {
    TerminateProcess(process_, 0);
  }
  close_handle(job_);
  close_handle(process_);
}

core::Result<void>
VoiceSidecar::ensure_running(const VoiceSidecarOptions& opts, const core::CancellationToken& cancel,
                             const std::function<void(const std::string&)>& on_status) {
  using Res = core::Result<void>;

  if (cancel.is_cancelled()) {
    return Res::err("Cancelled");
  }

  auto parsed = core::url::parse_http_url(opts.base_url);
  if (!parsed) {
    return Res::err("Invalid voice server URL: " + parsed.error());
  }

  const bool local = is_local_url(opts.base_url);
  const std::string health_url = parsed.value().origin() + "/health";
  WinHttpClient http;
  if (check_health(http, health_url, local, cancel)) {
    return Res::ok();
  }
  if (cancel.is_cancelled()) {
    return Res::err("Cancelled");
  }

  if (!local) {
    return Res::ok();
  }

  const std::uint16_t port = extract_local_port(opts.base_url).value_or(core::kDefaultVoicePort);

  auto script_res = locate_script(opts.script_path);
  if (!script_res) {
    return Res::err(std::move(script_res.error()));
  }
  const fs::path script_file = script_res.value();

  auto python_res = locate_python(opts.python_path, script_file);
  if (!python_res) {
    return Res::err(std::move(python_res.error()));
  }
  const fs::path python_exe = python_res.value();

  stop_requested_.store(false, std::memory_order_release);

  bool need_spawn = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (process_ != nullptr && WaitForSingleObject(process_, 0) != WAIT_TIMEOUT) {
      close_handle(job_);
      close_handle(process_);
    }
    need_spawn = (process_ == nullptr);
  }

  if (need_spawn) {
    if (on_status) {
      on_status("Starting local voice server...");
    }

    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                OPEN_EXISTING, 0, nullptr);
    std::error_code log_ec;
    const fs::path log_dir = app_config_dir();
    fs::create_directories(log_dir, log_ec);
    const fs::path log_file = log_dir / L"voice-sidecar.log";
    HANDLE log_out =
        CreateFileW(log_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log_out == INVALID_HANDLE_VALUE) {
      log_out = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                            OPEN_EXISTING, 0, nullptr);
    }

    std::wstring command = quoted(python_exe) + L" " + quoted(script_file) +
                           L" --host 127.0.0.1 --port " + std::to_wstring(port);
    // Preload named models only. Custom paths still work through the multipart request.
    if (!opts.preload_stt.empty() &&
        opts.preload_stt.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789./_-") ==
            std::string::npos) {
      command += L" --preload-stt=" + utf8_to_wide(opts.preload_stt);
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (nul_in != INVALID_HANDLE_VALUE && log_out != INVALID_HANDLE_VALUE) {
      startup.dwFlags = STARTF_USESTDHANDLES;
      startup.hStdInput = nul_in;
      startup.hStdOutput = log_out;
      startup.hStdError = log_out;
    }

    PROCESS_INFORMATION info{};
    const std::wstring work_dir = script_file.parent_path().wstring();
    const BOOL created =
        CreateProcessW(nullptr, command.data(), nullptr, nullptr,
                       (startup.dwFlags & STARTF_USESTDHANDLES) != 0 ? TRUE : FALSE,
                       CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                       work_dir.empty() ? nullptr : work_dir.c_str(), &startup, &info);

    if (nul_in != INVALID_HANDLE_VALUE) {
      CloseHandle(nul_in);
    }
    if (log_out != INVALID_HANDLE_VALUE) {
      CloseHandle(log_out);
    }

    if (!created) {
      return Res::err("Failed to launch Python voice server (" +
                      wide_to_utf8(python_exe.wstring()) +
                      "). Run scripts/setup-voice.ps1 to verify the installation.");
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
      AssignProcessToJobObject(job, info.hProcess);
    }

    ResumeThread(info.hThread);
    CloseHandle(info.hThread);

    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stop_requested_.load(std::memory_order_acquire) || cancel.is_cancelled()) {
        TerminateProcess(info.hProcess, 0);
        close_handle(job);
        CloseHandle(info.hProcess);
        return Res::err("Cancelled");
      }
      close_handle(job_);
      close_handle(process_);
      job_ = job;
      process_ = info.hProcess;
    }
  }

  const auto deadline = std::chrono::steady_clock::now() + kStartupTimeout;
  while (true) {
    if (cancel.is_cancelled() || stop_requested_.load(std::memory_order_acquire)) {
      stop();
      return Res::err("Cancelled");
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (process_ != nullptr && WaitForSingleObject(process_, 0) != WAIT_TIMEOUT) {
        DWORD exit_code = 0;
        GetExitCodeProcess(process_, &exit_code);
        close_handle(job_);
        close_handle(process_);
        return Res::err("Local voice server exited prematurely (exit code " +
                        std::to_string(exit_code) +
                        "). Run scripts/setup-voice.ps1 to verify the voice environment.");
      }
    }

    if (check_health(http, health_url, true, cancel)) {
      if (on_status) {
        on_status("Voice server ready.");
      }
      return Res::ok();
    }

    if (cancel.is_cancelled() || stop_requested_.load(std::memory_order_acquire)) {
      stop();
      return Res::err("Cancelled");
    }

    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      stop();
      return Res::err("Timed out waiting for local voice server on port " + std::to_string(port) +
                      ". Run scripts/setup-voice.ps1 to check the voice environment.");
    }

    const auto sleep_until = std::min(deadline, now + kPollInterval);
    while (std::chrono::steady_clock::now() < sleep_until) {
      if (cancel.is_cancelled() || stop_requested_.load(std::memory_order_acquire)) {
        stop();
        return Res::err("Cancelled");
      }
      Sleep(kWaitSliceMs);
    }
  }
}

} // namespace templlm::win32

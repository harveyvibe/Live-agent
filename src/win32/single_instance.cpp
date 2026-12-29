#include "win32/single_instance.hpp"

#include <string>
#include <tlhelp32.h>
#include <vector>

namespace templlm::win32 {
namespace {

constexpr ULONGLONG kGraceMs = 5000;     // for the other copy to quit, or to finish starting
constexpr ULONGLONG kAfterKillMs = 2000; // for Windows to clean up after ending it
constexpr UINT kAnswerMs = 500;
constexpr DWORD kPollMs = 50;

// LIVE_AGENT_INSTANCE lets a development build run beside the installed app.
const std::wstring& instance_suffix() {
  static const std::wstring suffix = utf8_to_wide(get_env_utf8("LIVE_AGENT_INSTANCE"));
  return suffix;
}

HWND find_host() {
  const wchar_t* cls = SingleInstanceGuard::host_window_class();
  HWND host = FindWindowW(cls, nullptr);
  return host != nullptr ? host : FindWindowExW(HWND_MESSAGE, nullptr, cls, nullptr);
}

bool answers(HWND window) {
  DWORD_PTR ignored = 0;
  return SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, kAnswerMs, &ignored) != 0;
}

std::wstring image_path(DWORD pid) {
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process == nullptr)
    return {};
  std::wstring path(32768, L'\0');
  DWORD size = static_cast<DWORD>(path.size());
  const BOOL ok = QueryFullProcessImageNameW(process, 0, path.data(), &size);
  CloseHandle(process);
  path.resize(ok ? size : 0);
  return path;
}

bool same_build(DWORD pid) {
  const std::wstring theirs = image_path(pid);
  const std::wstring ours = image_path(GetCurrentProcessId());
  return theirs.empty() || ours.empty() || lstrcmpiW(theirs.c_str(), ours.c_str()) == 0;
}

ULONGLONG started_at(HANDLE process) {
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user))
    return 0;
  return (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

void end_process(DWORD pid, ULONGLONG started_before) {
  HANDLE process =
      OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
  if (process == nullptr)
    return;
  if (started_at(process) < started_before && TerminateProcess(process, 1))
    WaitForSingleObject(process, static_cast<DWORD>(kAfterKillMs));
  CloseHandle(process);
}

// A copy that hangs while quitting may already have lost its window, so fall back to the name.
// A named development instance never does: it could hit the installed app.
std::vector<DWORD> copies_to_end() {
  if (HWND host = find_host()) {
    DWORD pid = 0;
    GetWindowThreadProcessId(host, &pid);
    return {pid};
  }
  std::vector<DWORD> pids;
  if (!instance_suffix().empty())
    return pids;
  DWORD session = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &session);
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE)
    return pids;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = Process32FirstW(snapshot, &entry); more;
       more = Process32NextW(snapshot, &entry)) {
    DWORD theirs = 0;
    if (entry.th32ProcessID != GetCurrentProcessId() &&
        lstrcmpiW(entry.szExeFile, L"LiveAgent.exe") == 0 &&
        ProcessIdToSessionId(entry.th32ProcessID, &theirs) && theirs == session) {
      pids.push_back(entry.th32ProcessID);
    }
  }
  CloseHandle(snapshot);
  return pids;
}

} // namespace

SingleInstanceGuard::~SingleInstanceGuard() {
  if (mutex_ != nullptr)
    CloseHandle(mutex_);
}

UINT SingleInstanceGuard::focus_message_id() {
  static const UINT msg_id = RegisterWindowMessageW(L"LiveAgentFocusExisting");
  return msg_id;
}

const wchar_t* SingleInstanceGuard::host_window_class() {
  static const std::wstring name = L"LiveAgentHostMessageWindow" + instance_suffix();
  return name.c_str();
}

bool SingleInstanceGuard::try_lock() {
  if (mutex_ != nullptr)
    return true;
  static const std::wstring name = L"Local\\LiveAgentSingleInstanceMutex" + instance_suffix();
  mutex_ = CreateMutexW(nullptr, FALSE, name.c_str());
  if (mutex_ == nullptr || GetLastError() != ERROR_ALREADY_EXISTS)
    return mutex_ != nullptr;
  // The mutex exists for as long as anyone has it open, so do not keep it open while waiting.
  CloseHandle(mutex_);
  mutex_ = nullptr;
  return false;
}

SingleInstanceGuard::Claim SingleInstanceGuard::claim() {
  return replace_or_focus(false);
}

bool SingleInstanceGuard::quit_running() {
  SingleInstanceGuard guard;
  return guard.replace_or_focus(true) == Claim::Primary;
}

SingleInstanceGuard::Claim SingleInstanceGuard::replace_or_focus(bool always_replace) {
  const ULONGLONG our_start = started_at(GetCurrentProcess());
  ULONGLONG deadline = GetTickCount64() + kGraceMs;
  bool asked_to_quit = false;
  bool ended = false;

  while (!try_lock()) {
    if (GetTickCount64() >= deadline) {
      if (ended)
        return Claim::Stuck;
      for (const DWORD pid : copies_to_end())
        end_process(pid, our_start);
      ended = true;
      deadline = GetTickCount64() + kAfterKillMs;
      continue;
    }
    HWND host = asked_to_quit ? nullptr : find_host();
    if (host != nullptr && answers(host)) {
      DWORD pid = 0;
      GetWindowThreadProcessId(host, &pid);
      if (!always_replace && same_build(pid)) {
        AllowSetForegroundWindow(pid);
        PostMessageW(host, focus_message_id(), 0, 0);
        return Claim::Existing;
      }
      PostMessageW(host, WM_COMMAND, kQuitCommand, 0);
      asked_to_quit = true;
    }
    Sleep(kPollMs);
  }
  return Claim::Primary;
}

} // namespace templlm::win32

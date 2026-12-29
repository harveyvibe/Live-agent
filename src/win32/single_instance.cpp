#include "win32/single_instance.hpp"

namespace snippet::win32 {
namespace {

constexpr const wchar_t* kMutexName = L"Local\\SnippetCppSingleInstanceMutex";
constexpr const wchar_t* kFocusMessageName = L"SnippetCppFocusExisting";
constexpr const wchar_t* kHostWindowClass = L"SnippetHostMessageWindow";

} // namespace

SingleInstanceGuard::SingleInstanceGuard() {
  mutex_ = CreateMutexW(nullptr, FALSE, kMutexName);
  if (mutex_ != nullptr && GetLastError() != ERROR_ALREADY_EXISTS) {
    is_primary_ = true;
  }
}

SingleInstanceGuard::~SingleInstanceGuard() {
  if (mutex_ != nullptr) {
    CloseHandle(mutex_);
    mutex_ = nullptr;
  }
}

UINT SingleInstanceGuard::focus_message_id() {
  static const UINT msg_id = RegisterWindowMessageW(kFocusMessageName);
  return msg_id;
}

void SingleInstanceGuard::notify_existing() const {
  const UINT msg_id = focus_message_id();
  if (msg_id == 0)
    return;

  // Locate either a hidden top-level host window or a legacy HWND_MESSAGE host window,
  // because HWND_BROADCAST never delivers messages to HWND_MESSAGE windows.
  HWND existing = FindWindowW(kHostWindowClass, nullptr);
  if (!existing) {
    existing = FindWindowExW(HWND_MESSAGE, nullptr, kHostWindowClass, nullptr);
  }
  if (existing) {
    DWORD pid = 0;
    GetWindowThreadProcessId(existing, &pid);
    if (pid != 0) {
      AllowSetForegroundWindow(pid);
    }
    PostMessageW(existing, msg_id, 0, 0);
    return;
  }
  PostMessageW(HWND_BROADCAST, msg_id, 0, 0);
}

} // namespace snippet::win32

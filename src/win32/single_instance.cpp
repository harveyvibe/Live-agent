#include "win32/single_instance.hpp"

namespace snippet::win32 {
namespace {

constexpr const wchar_t* kMutexName = L"Local\\SnippetCppSingleInstanceMutex";
constexpr const wchar_t* kFocusMessageName = L"SnippetCppFocusExisting";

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
  if (msg_id != 0) {
    PostMessageW(HWND_BROADCAST, msg_id, 0, 0);
  }
}

} // namespace snippet::win32

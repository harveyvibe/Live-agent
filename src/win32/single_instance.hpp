#pragma once

#include "win32/win_utils.hpp"

namespace templlm::win32 {

// Host window command that quits the app. It equals the tray menu's "Quit", so versions that
// predate this class's takeover understand it too.
inline constexpr UINT kQuitCommand = 2006;

// Keeps one LiveAgent running per sign-in session, without ever leaving the user with none: a
// running copy that hangs, or that is a different build, gives way to the one just launched.
class SingleInstanceGuard {
public:
  enum class Claim {
    Primary,  // this process is the app now
    Existing, // the same build is running and has been brought to the front
    Stuck,    // another copy holds on and cannot be ended, for example because it is elevated
  };

  SingleInstanceGuard() = default;
  ~SingleInstanceGuard();

  SingleInstanceGuard(const SingleInstanceGuard&) = delete;
  SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

  [[nodiscard]] Claim claim();

  // Asks the running copy to quit and ends it if it does not. True when none is left.
  [[nodiscard]] static bool quit_running();

  [[nodiscard]] static UINT focus_message_id();
  [[nodiscard]] static const wchar_t* host_window_class();

private:
  [[nodiscard]] bool try_lock();
  [[nodiscard]] Claim replace_or_focus(bool always_replace);

  HANDLE mutex_ = nullptr;
};

} // namespace templlm::win32

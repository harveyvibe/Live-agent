#pragma once

#include "win32/win_utils.hpp"

namespace snippet::win32 {

// Prevents multiple Snippet background instances and provides a broadcast message
// to wake the existing instance when launched a second time.
class SingleInstanceGuard {
public:
  SingleInstanceGuard();
  ~SingleInstanceGuard();

  SingleInstanceGuard(const SingleInstanceGuard&) = delete;
  SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

  [[nodiscard]] bool is_primary() const noexcept { return is_primary_; }
  void notify_existing() const;

  [[nodiscard]] static UINT focus_message_id();

private:
  HANDLE mutex_ = nullptr;
  bool is_primary_ = false;
};

} // namespace snippet::win32

#include "win32/selection_replacement.hpp"

#include "core/utf8.hpp"

#include <atomic>
#include <mutex>
#include <vector>

namespace templlm::win32 {
namespace {

struct Snapshot {
  std::uint64_t id = 0;
  CaptureTarget target;
  std::string text;
  std::vector<std::int32_t> focus_id;
};

std::mutex g_snapshot_mutex;
std::optional<Snapshot> g_snapshot;
std::atomic<std::uint64_t> g_next_id{1};

std::string changed_error() {
  return "The original selection changed or is no longer confirmed editable. Select the text and "
         "open TempLLM again, or use Copy.";
}

void send_unicode_single_line(std::wstring_view wide) {
  std::vector<INPUT> inputs;
  inputs.reserve(wide.size() * 2);
  for (wchar_t ch : wide) {
    INPUT down{};
    down.type = INPUT_KEYBOARD;
    down.ki.wScan = static_cast<WORD>(ch);
    down.ki.dwFlags = KEYEVENTF_UNICODE;
    inputs.push_back(down);

    INPUT up = down;
    up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    inputs.push_back(up);
  }
  if (!inputs.empty()) {
    SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
  }
}

void send_ctrl_v() {
  INPUT inputs[4]{};
  inputs[0].type = INPUT_KEYBOARD;
  inputs[0].ki.wVk = VK_CONTROL;
  inputs[1].type = INPUT_KEYBOARD;
  inputs[1].ki.wVk = 'V';
  inputs[2].type = INPUT_KEYBOARD;
  inputs[2].ki.wVk = 'V';
  inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
  inputs[3].type = INPUT_KEYBOARD;
  inputs[3].ki.wVk = VK_CONTROL;
  inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(4, inputs, sizeof(INPUT));
}

} // namespace

core::Result<void> validate_replacement_text(std::string_view utf8) {
  if (core::utf8::trim_ascii(utf8).empty()) {
    return core::Result<void>::err("This response cannot be inserted. Use Copy instead.");
  }
  const std::wstring wide = utf8_to_wide(utf8);
  if (wide.empty() || wide.size() > 32000) {
    return core::Result<void>::err("This response cannot be inserted. Use Copy instead.");
  }
  std::size_t idx = 0;
  while (idx < utf8.size()) {
    const auto cp = core::utf8::next_codepoint(utf8, idx);
    if (!cp.has_value()) {
      return core::Result<void>::err("This response cannot be inserted. Use Copy instead.");
    }
    if (core::utf8::is_control(*cp) && *cp != '\t' && *cp != '\n' && *cp != '\r') {
      return core::Result<void>::err("This response cannot be inserted. Use Copy instead.");
    }
  }
  return core::Result<void>::ok();
}

std::string to_windows_crlf(std::string_view utf8) {
  std::string out;
  out.reserve(utf8.size() + 16);
  for (std::size_t i = 0; i < utf8.size(); ++i) {
    if (utf8[i] == '\r') {
      if (i + 1 < utf8.size() && utf8[i + 1] == '\n')
        ++i;
      out.append("\r\n");
    } else if (utf8[i] == '\n') {
      out.append("\r\n");
    } else {
      out.push_back(utf8[i]);
    }
  }
  return out;
}

std::optional<std::uint64_t> remember_replacement_target(const CaptureTarget& target,
                                                         const CapturedSelection& selection) {
  std::lock_guard<std::mutex> lock(g_snapshot_mutex);
  g_snapshot.reset();
  if (selection.editability != Editability::Editable || selection.truncated ||
      !selection.focus_id.has_value() || selection.focus_id->empty()) {
    return std::nullopt;
  }
  const std::uint64_t id = g_next_id.fetch_add(1, std::memory_order_relaxed);
  g_snapshot = Snapshot{id, target, selection.text, *selection.focus_id};
  return id;
}

void clear_replacement_target() {
  std::lock_guard<std::mutex> lock(g_snapshot_mutex);
  g_snapshot.reset();
}

core::Result<void> replace_selection(std::uint64_t id, std::string_view utf8_text) {
  if (auto ok = validate_replacement_text(utf8_text); !ok)
    return ok;

  Snapshot snap;
  {
    std::lock_guard<std::mutex> lock(g_snapshot_mutex);
    if (!g_snapshot.has_value() || g_snapshot->id != id) {
      return core::Result<void>::err(
          "This selection is no longer available. Select the text and open TempLLM again.");
    }
    snap = std::move(*g_snapshot);
    g_snapshot.reset();
  }

  if (auto ok = snap.target.activate(); !ok)
    return ok;
  if (auto ok = wait_for_shortcut_release(std::chrono::steady_clock::now() +
                                          std::chrono::milliseconds(300));
      !ok) {
    return ok;
  }

  const UiaProbeResult probe = probe_uia_selection(snap.target, std::chrono::milliseconds(600));
  std::string current_text;
  if (probe.text.has_value()) {
    current_text = *probe.text;
  } else if (probe.editability == Editability::Editable) {
    auto copied = capture_via_clipboard_copy(snap.target, std::chrono::milliseconds(1200));
    if (!copied)
      return core::Result<void>::err(changed_error());
    auto [norm, trunc] = normalize_selection_text(copied.value());
    if (trunc)
      return core::Result<void>::err(changed_error());
    current_text = std::move(norm);
  } else {
    return core::Result<void>::err(changed_error());
  }

  if (probe.editability != Editability::Editable || probe.truncated || current_text != snap.text ||
      !probe.focus_id.has_value() || *probe.focus_id != snap.focus_id) {
    return core::Result<void>::err(changed_error());
  }

  if (auto ok = snap.target.validate(); !ok)
    return ok;

  const bool multiline = utf8_text.find('\n') != std::string_view::npos ||
                         utf8_text.find('\r') != std::string_view::npos;
  if (multiline) {
    // Leave pasted text on the clipboard because editors/browsers consume paste asynchronously.
    if (auto ok = write_clipboard_text(to_windows_crlf(utf8_text)); !ok)
      return ok;
    send_ctrl_v();
  } else {
    send_unicode_single_line(utf8_to_wide(utf8_text));
  }

  return core::Result<void>::ok();
}

} // namespace templlm::win32

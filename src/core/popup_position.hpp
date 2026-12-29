#pragma once

#include <optional>

namespace templlm::core {

struct ScreenRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

struct SelectionBounds {
  ScreenRect first;
  ScreenRect last;
};

struct ScreenPoint {
  int x = 0;
  int y = 0;
};

struct PopupSize {
  int width = 510;
  int height = 420;
};

struct PopupPositionInput {
  std::optional<SelectionBounds> bounds;
  std::optional<ScreenPoint> cursor;
  ScreenRect work_area;
  PopupSize size;
  double scale_factor = 1.0;
};

// Direct C++ port of src/popupPosition.ts. All coordinates are physical pixels;
// logical gap/inset values are scaled by scale_factor.
[[nodiscard]] std::optional<ScreenPoint> compute_popup_position(const PopupPositionInput& input);

} // namespace templlm::core

#include "core/popup_position.hpp"

#include <algorithm>
#include <cmath>

namespace templlm::core {

std::optional<ScreenPoint> compute_popup_position(const PopupPositionInput& input) {
  if (!input.bounds.has_value() && !input.cursor.has_value()) {
    return std::nullopt;
  }

  const double scale = input.scale_factor > 0.0 ? input.scale_factor : 1.0;
  const double inset = 24.0 * scale;
  const double gap = 8.0 * scale;

  const double wa_x = static_cast<double>(input.work_area.x);
  const double wa_y = static_cast<double>(input.work_area.y);
  const double wa_bottom = wa_y + static_cast<double>(input.work_area.height);
  const double max_x = std::max(wa_x, wa_x + static_cast<double>(input.work_area.width) -
                                          static_cast<double>(input.size.width));
  const double max_y = std::max(wa_y, wa_bottom - static_cast<double>(input.size.height));

  double x = 0.0;
  double below = 0.0;
  double above = 0.0;
  if (input.bounds.has_value()) {
    const auto& b = *input.bounds;
    x = static_cast<double>(b.last.x) - inset;
    below = static_cast<double>(b.last.y + b.last.height) + gap - inset;
    above = static_cast<double>(b.first.y) - gap - static_cast<double>(input.size.height) + inset;
  } else {
    const auto& c = *input.cursor;
    x = static_cast<double>(c.x) + 8.0 * scale - inset;
    below = static_cast<double>(c.y) + 10.0 * scale - inset;
    above =
        static_cast<double>(c.y) - 10.0 * scale - static_cast<double>(input.size.height) + inset;
  }

  const double y = (below <= max_y) ? below : above;
  return ScreenPoint{
      static_cast<int>(std::llround(std::clamp(x, wa_x, max_x))),
      static_cast<int>(std::llround(std::clamp(y, wa_y, max_y))),
  };
}

} // namespace templlm::core

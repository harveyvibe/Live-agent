#pragma once

#include "ui/reply_images.hpp"

#include <windows.h>

namespace templlm::ui {

void show_image_viewer(HWND owner, std::shared_ptr<ReplyImage> image);
void show_image_menu(HWND owner, POINT screen, std::shared_ptr<ReplyImage> image);

} // namespace templlm::ui

#pragma once

#include "win32/screen_capture.hpp"

#include <string>
#include <vector>

namespace templlm::win32 {

// What the user is pointing at. Screenshots do not contain the mouse pointer, so without this a
// model cannot know what "this" refers to.
struct PointerTarget {
  std::string text;   // the words under or right next to the pointer; may be empty
  std::string window; // title of the window under the pointer; may be empty
  std::string nearby; // all words in a wider area around the pointer, line by line
  // That area at its real size as base64 PNG. A small vision model can read it, while a whole
  // screen shrunk to its input size is a blur.
  std::string picture;
  bool looks_like_image = false; // whether that area is more than text on a plain background
};

struct OcrWord {
  std::string text;
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
};

// In-process Windows OCR with word positions, in image pixels. Empty when OCR is unavailable.
[[nodiscard]] std::vector<OcrWord> recognize_words(const BgraImage& image);

// Whether an area shows a photo or drawing. Letters are so thin that a background shows through
// everywhere in an interface, but not in a picture.
[[nodiscard]] bool looks_like_image(const BgraImage& image);

// The run of words on one line that is closest to a point, or "" when nothing is near it.
[[nodiscard]] std::string words_at(const std::vector<OcrWord>& words, double x, double y);

// Takes around 0.2 s. Must not run on a UI thread.
[[nodiscard]] PointerTarget read_pointer_target();

} // namespace templlm::win32

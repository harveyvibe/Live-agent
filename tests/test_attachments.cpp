#include "core/attachments.hpp"
#include "core/utf8.hpp"

#include <cstdint>
#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace templlm::core;

namespace {

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
  return std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(sv.data()),
                                   reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
}

} // namespace

TEST_CASE("Attachments handle Unicode, BOM, CRLF line ranges, and blank lines") {
  Attachments atts;
  const std::string content = "\xEF\xBB\xBF"
                              "first \xC3\xA9\r\n"
                              "\r\n"
                              "third \xE2\x9C\x93\r\n"
                              "\r\n"
                              "fifth";
  const auto bytes = to_bytes(content);
  const auto added = atts.add("notes.md", bytes);
  REQUIRE(added.is_ok());
  REQUIRE(added.value().size() == 1u);
  CHECK(added.value()[0].file_id == "file-1");
  CHECK(added.value()[0].name == "notes.md");
  CHECK(added.value()[0].total_lines == 5u);

  const auto excerpt = atts.read("file-1", 2, 3);
  REQUIRE(excerpt.is_ok());
  CHECK(excerpt.value().start_line == 2u);
  CHECK(excerpt.value().end_line == 4u);
  CHECK(excerpt.value().total_lines == 5u);
  CHECK(excerpt.value().truncated == true);
  CHECK(excerpt.value().content == "\r\nthird \xE2\x9C\x93\r\n\r\n");

  const auto full = atts.read("file-1", 1, 5);
  REQUIRE(full.is_ok());
  CHECK(full.value().truncated == false);
  CHECK(full.value().start_line == 1u);
  CHECK(full.value().end_line == 5u);
  CHECK(full.value().content.starts_with("first \xC3\xA9\r\n"));
}

TEST_CASE("Attachments reject out-of-range reads and invalid files") {
  Attachments atts;
  const auto sample = to_bytes("alpha\nbeta\ngamma");
  REQUIRE(atts.add("sample.txt", sample).is_ok());

  SUBCASE("Out-of-range reads") {
    CHECK(atts.read("file-1", 0, 1).is_err());
    CHECK(atts.read("file-1", 4, 1).is_err());
    CHECK(atts.read("file-1", 1, 0).is_err());
    CHECK(atts.read("file-1", 1, 121).is_err());
    CHECK(atts.read("file-99", 1, 1).is_err());
  }

  SUBCASE("Binary, NUL, and invalid UTF-8") {
    const auto nul = to_bytes(std::string_view("ab\0cd", 5));
    CHECK(atts.add("nul.txt", nul).is_err());

    const auto bell = to_bytes("hello\x07world");
    CHECK(atts.add("ctrl.txt", bell).is_err());

    const auto bad_utf8 = to_bytes("\xFF\xFE");
    CHECK(atts.add("bad.txt", bad_utf8).is_err());

    const auto truncated_utf8 = to_bytes("\xE2\x82");
    CHECK(atts.add("trunc.txt", truncated_utf8).is_err());
  }

  SUBCASE("Unsupported extensions and path traversal") {
    CHECK(atts.add("doc.pdf", sample).is_err());
    CHECK(atts.add("pic.png", sample).is_err());
    CHECK(atts.add("../secret.txt", sample).is_err());
    CHECK(atts.add("dir/file.txt", sample).is_err());
    CHECK(atts.add("dir\\file.txt", sample).is_err());
    CHECK(atts.add("", sample).is_err());
  }

  SUBCASE("Oversized and empty files") {
    const std::vector<std::uint8_t> oversized(kMaxAttachmentFileBytes + 1,
                                              static_cast<std::uint8_t>('a'));
    CHECK(atts.add("big.txt", oversized).is_err());

    CHECK(atts.add("empty.txt", {}).is_err());
    const auto ws = to_bytes("   \r\n\t  ");
    CHECK(atts.add("ws.txt", ws).is_err());
    const auto bom_only = to_bytes("\xEF\xBB\xBF");
    CHECK(atts.add("bom.txt", bom_only).is_err());
  }
}

TEST_CASE("Attachments enforce 5-file and 2MB total limits") {
  SUBCASE("Five file limit") {
    Attachments atts;
    const auto content = to_bytes("hello");
    for (int i = 0; i < 5; ++i) {
      CHECK(atts.add("f" + std::to_string(i) + ".txt", content).is_ok());
    }
    CHECK(atts.add("f5.txt", content).is_err());
  }

  SUBCASE("2MB total limit") {
    Attachments atts;
    const std::vector<std::uint8_t> half_mb(kMaxAttachmentFileBytes,
                                            static_cast<std::uint8_t>('x'));
    for (int i = 0; i < 4; ++i) {
      REQUIRE(atts.add("chunk" + std::to_string(i) + ".txt", half_mb).is_ok());
    }
    const auto extra = to_bytes("overflow");
    const auto res = atts.add("fifth.txt", extra);
    REQUIRE(res.is_err());
    CHECK(res.error().find("2 MB") != std::string::npos);
  }
}

TEST_CASE("Removal and clear revoke IDs monotonically while snapshots stay immutable") {
  Attachments atts;
  REQUIRE(atts.add("one.txt", to_bytes("line one")).is_ok());
  REQUIRE(atts.add("two.txt", to_bytes("line two")).is_ok());

  const std::vector<AttachmentInfo> snapshot = atts.infos();
  const auto in_flight_excerpt = atts.read("file-1", 1, 1);
  REQUIRE(in_flight_excerpt.is_ok());

  REQUIRE(atts.remove("file-1").is_ok());
  CHECK(atts.remove("file-1").is_err());
  CHECK(atts.read("file-1", 1, 1).is_err());
  CHECK(atts.infos().size() == 1u);
  CHECK(snapshot.size() == 2u);
  CHECK(snapshot[0].file_id == "file-1");
  CHECK(in_flight_excerpt.value().content == "line one");

  atts.clear();
  CHECK(atts.infos().empty());
  CHECK(atts.read("file-2", 1, 1).is_err());
  CHECK(snapshot[1].file_id == "file-2");

  const auto next = atts.add("three.txt", to_bytes("line three"));
  REQUIRE(next.is_ok());
  REQUIRE(next.value().size() == 1u);
  CHECK(next.value()[0].file_id == "file-3");
}

TEST_CASE("FileExcerpt::evidence shrinks JSON payload safely on UTF-8 boundaries") {
  std::string unicode_body;
  for (int i = 0; i < 300; ++i) {
    unicode_body.append("\xF0\x9F\x98\x80"); // 4-byte emoji
    if (i % 20 == 19)
      unicode_body.push_back('\n');
  }

  FileExcerpt excerpt;
  excerpt.file_id = "file-1";
  excerpt.name = "emoji.md";
  excerpt.start_line = 1;
  excerpt.end_line = 15;
  excerpt.total_lines = 15;
  excerpt.content = unicode_body;
  excerpt.truncated = false;

  const auto res = excerpt.evidence(800);
  REQUIRE(res.is_ok());
  CHECK(res.value().size() <= 800u);
  CHECK(utf8::is_valid(res.value()));

  const auto parsed = nlohmann::json::parse(res.value());
  CHECK(parsed.at("file").at("truncated").get<bool>() == true);
  const std::string shrunk = parsed.at("file").at("content").get<std::string>();
  CHECK(utf8::is_valid(shrunk));
  CHECK(shrunk.size() < unicode_body.size());

  CHECK(excerpt.evidence(100).is_err());
}

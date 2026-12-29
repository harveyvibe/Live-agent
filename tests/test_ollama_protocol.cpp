#include "core/ollama_protocol.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using namespace templlm::core;

TEST_CASE("canonical_model_name and normalize_base_url") {
  CHECK(ollama::canonical_model_name("llama3") == "llama3:latest");
  CHECK(ollama::canonical_model_name("  llama3:8b  ") == "llama3:8b");
  CHECK(ollama::canonical_model_name("localhost:5000/org/model") ==
        "localhost:5000/org/model:latest");
  CHECK(ollama::canonical_model_name("localhost:5000/org/model:q4") ==
        "localhost:5000/org/model:q4");

  const auto ok = ollama::normalize_base_url("  http://localhost:11434/// ");
  REQUIRE(ok.is_ok());
  CHECK(ok.value() == "http://localhost:11434");

  CHECK(ollama::normalize_base_url("ftp://localhost:11434").is_err());
  CHECK(ollama::normalize_base_url("not-a-url").is_err());
}

TEST_CASE("Ollama request builders produce expected JSON payloads") {
  GenerationRequest req;
  req.model = "qwen3:8b";
  req.thinking = true;
  req.messages = {
      ChatMessage{ChatRole::User, "Hello", std::nullopt, {}, std::nullopt, std::nullopt}};

  const auto no_tools = ollama::build_chat_request(req, {});
  CHECK(no_tools.at("model").get<std::string>() == "qwen3:8b");
  CHECK(no_tools.at("stream").get<bool>() == true);
  CHECK(no_tools.at("think").get<bool>() == true);
  CHECK(no_tools.at("options").at("num_ctx").get<std::uint32_t>() == ollama::kChatContextTokens);
  CHECK(no_tools.at("keep_alive") == "5m");
  CHECK_FALSE(no_tools.at("options").contains("num_predict"));

  auto limited = req;
  limited.context_tokens = 4096;
  limited.max_output_tokens = 220;
  limited.keep_alive = "2m";
  limited.all_layers_on_gpu = true;
  const auto live = ollama::build_chat_request(limited, {});
  CHECK(live.at("options").at("num_ctx") == 4096u);
  CHECK(live.at("options").at("num_gpu") == 99);
  CHECK(live.at("options").at("num_predict") == 220u);
  CHECK(live.at("keep_alive") == "2m");
  CHECK(!no_tools.contains("tools"));

  const nlohmann::json tool_def = {{"type", "function"}};
  const auto with_tools = ollama::build_chat_request(req, {tool_def});
  REQUIRE(with_tools.contains("tools"));
  CHECK(with_tools.at("tools").size() == 1u);

  const OcrGenerationOptions opts{1024, 8192};
  const auto ocr = ollama::build_generate_ocr_request("glm-ocr:latest", "YWJj", opts);
  CHECK(ocr.at("keep_alive") == "5m");
  CHECK(ocr.at("model").get<std::string>() == "glm-ocr:latest");
  CHECK(ocr.at("stream").get<bool>() == true);
  CHECK(ocr.at("images")[0].get<std::string>() == "YWJj");
  CHECK(ocr.at("options").at("temperature").get<double>() == doctest::Approx(0.0));
  CHECK(ocr.at("options").at("num_predict").get<std::uint32_t>() == 1024u);
  CHECK(ocr.at("options").at("num_ctx").get<std::uint32_t>() == 8192u);
  CHECK(!ocr.at("prompt").get<std::string>().empty());

  const auto preload = ollama::build_preload_request("gemma3:4b");
  CHECK(preload.at("keep_alive") == "5m");
  CHECK(preload.at("model").get<std::string>() == "gemma3:4b");
  CHECK(preload.at("messages").is_array());
  CHECK(preload.at("messages").empty());
  CHECK(preload.at("stream").get<bool>() == false);
  CHECK(preload.at("options").at("num_ctx").get<std::uint32_t>() == ollama::kChatContextTokens);
}

TEST_CASE("parse_tags_response, detect_tool_support, and detect_vision_support") {
  const auto tags =
      ollama::parse_tags_response(R"({"models":[{"name":"a:latest"},{"name":"b:7b"}]})");
  REQUIRE(tags.is_ok());
  REQUIRE(tags.value().size() == 2u);
  CHECK(tags.value()[0].name == "a:latest");
  CHECK(tags.value()[1].name == "b:7b");
  CHECK(ollama::parse_tags_response("{bad json").is_err());

  CHECK(ollama::detect_tool_support({{"capabilities", {"completion", "Tools"}}}) == true);
  CHECK(ollama::detect_tool_support({{"capabilities", {"completion"}}}) == false);
  CHECK(!ollama::detect_tool_support(nlohmann::json::object()).has_value());
  CHECK(!ollama::detect_tool_support(nlohmann::json::array()).has_value());

  CHECK(ollama::detect_vision_support({{"capabilities", {"completion", "Vision"}}}) == true);
  CHECK(ollama::detect_vision_support({{"projector_info", {{"dim", 1024}}}}) == true);
  CHECK(ollama::detect_vision_support({{"model_info", {{"clip.mmproj.version", 1}}}}) == true);
  CHECK(ollama::detect_vision_support({{"model_info", {{"llama.vision.layers", 12}}}}) == true);
  CHECK(ollama::detect_vision_support({{"capabilities", {"completion"}}}) == false);
}

TEST_CASE("parse_chat_chunk and parse_generate_chunk handle deltas, tools, and >16 cap") {
  const std::string chunk_json = R"({
    "message": {
      "content": "Hi",
      "thinking": "Hmm",
      "tool_calls": [
        {"function": {"name": "web_search", "arguments": {"query": "test"}}},
        {"function": {"name": "read_webpage", "arguments": "{\"url\":\"https://example.com\"}"}}
      ]
    },
    "done": false
  })";
  const auto chunk = ollama::parse_chat_chunk(chunk_json);
  REQUIRE(chunk.is_ok());
  CHECK(chunk.value().content_delta == "Hi");
  CHECK(chunk.value().thinking_delta == "Hmm");
  CHECK(chunk.value().done == false);
  REQUIRE(chunk.value().tool_calls.size() == 2u);
  CHECK(chunk.value().tool_calls[0].function.arguments.at("query").get<std::string>() == "test");
  CHECK(chunk.value().tool_calls[1].function.arguments.at("url").get<std::string>() ==
        "https://example.com");

  nlohmann::json too_many = {{"message", {{"tool_calls", nlohmann::json::array()}}}};
  for (std::size_t i = 0; i <= ollama::kMaxToolCallsPerResponse; ++i) {
    too_many["message"]["tool_calls"].push_back(
        {{"function", {{"name", "web_search"}, {"arguments", {{"query", "x"}}}}}});
  }
  CHECK(ollama::parse_chat_chunk(too_many.dump()).is_err());

  const auto gen = ollama::parse_generate_chunk(R"({"response":"text","done":true})");
  REQUIRE(gen.is_ok());
  CHECK(gen.value().response_delta == "text");
  CHECK(gen.value().done == true);
  CHECK(ollama::parse_generate_chunk("invalid").is_err());
}

TEST_CASE("OcrOutputGuard and deduplicate_ocr_output stop repeated blocks and strip empty fences") {
  const std::string block = "First repeated OCR line containing plenty of text.\n"
                            "Second repeated OCR line containing plenty of text.\n"
                            "Third repeated OCR line containing plenty of text.\n";

  ollama::OcrOutputGuard guard;
  CHECK(!guard.push(block).has_value());
  const auto stopped = guard.push(block);
  REQUIRE(stopped.has_value());
  CHECK(stopped->find("First repeated") != std::string::npos);
  CHECK(stopped->find("First repeated", stopped->find("First repeated") + 1) == std::string::npos);
  CHECK(!guard.push("more").has_value());
  CHECK(!guard.finish().has_value());

  const std::string with_empty_fence = "Header\n```python\n   \n```\nBody\n```\nkeep()\n```";
  const std::string cleaned = ollama::deduplicate_ocr_output(with_empty_fence);
  CHECK(cleaned.find("```python") == std::string::npos);
  CHECK(cleaned.find("Header") != std::string::npos);
  CHECK(cleaned.find("keep()") != std::string::npos);
}

TEST_CASE("map_http_status_error translates 404 model not found and preserves server messages") {
  const auto not_found =
      ollama::map_http_status_error(404, R"({"error":"model 'foo:latest' not found"})");
  CHECK(not_found.message == "The selected Ollama model is not installed.");

  const auto custom = ollama::map_http_status_error(500, R"({"error":"out of memory"})");
  CHECK(custom.message == "out of memory");

  const auto raw = ollama::map_http_status_error(503, "bad gateway");
  CHECK(raw.message == "Ollama request failed (HTTP 503).");
}

#include "core/openai_protocol.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using namespace templlm::core;

TEST_CASE("openai::normalize_base_url trims whitespace, trailing slashes, and validates scheme") {
  const auto ok = openai::normalize_base_url("  http://127.0.0.1:9000/v1/// ");
  REQUIRE(ok.is_ok());
  CHECK(ok.value() == "http://127.0.0.1:9000/v1");

  const auto https_ok = openai::normalize_base_url("https://api.openai.com/v1/");
  REQUIRE(https_ok.is_ok());
  CHECK(https_ok.value() == "https://api.openai.com/v1");

  CHECK(openai::normalize_base_url("ftp://example.com/v1").is_err());
  CHECK(openai::normalize_base_url("not-a-url").is_err());
  CHECK(openai::normalize_base_url("").is_err());
}

TEST_CASE("openai::parse_models_response parses OpenAI data array and deduplicates") {
  const auto res = openai::parse_models_response(
      R"({"object":"list","data":[{"id":"gpt-4o"},{"id":"custom-model"},{"id":"gpt-4o"},{"id":""}]})");
  REQUIRE(res.is_ok());
  REQUIRE(res.value().size() == 2u);
  CHECK(res.value()[0].name == "gpt-4o");
  CHECK(res.value()[1].name == "custom-model");

  const auto fallback =
      openai::parse_models_response(R"({"models":[{"name":"local-a"},{"id":"local-b"}]})");
  REQUIRE(fallback.is_ok());
  REQUIRE(fallback.value().size() == 2u);
  CHECK(fallback.value()[0].name == "local-a");
  CHECK(fallback.value()[1].name == "local-b");

  CHECK(openai::parse_models_response("{invalid").is_err());
  CHECK(openai::parse_models_response(R"({"status":"ok"})").is_err());
}

TEST_CASE("openai::build_chat_request handles text, multimodal images, and tool call turns") {
  GenerationRequest req;
  req.model = "gpt-4o-mini";

  ChatMessage sys;
  sys.role = ChatRole::System;
  sys.content = "Be concise.";

  ChatMessage usr;
  usr.role = ChatRole::User;
  usr.content = "What is in this screenshot?";
  usr.images = std::vector<std::string>{"YWJj", "data:image/jpeg;base64,ZGVm"};

  ChatMessage asst;
  asst.role = ChatRole::Assistant;
  asst.tool_calls.push_back(
      ToolCall{ToolFunction{"web_search", nlohmann::json{{"query", "weather"}}}});

  ChatMessage tool;
  tool.role = ChatRole::Tool;
  tool.tool_name = "web_search";
  tool.content = R"({"result":"sunny"})";

  req.messages = {sys, usr, asst, tool};

  const nlohmann::json tool_def = {{"type", "function"}, {"function", {{"name", "web_search"}}}};
  const auto body = openai::build_chat_request(req, {tool_def}, true);

  CHECK(body.at("model").get<std::string>() == "gpt-4o-mini");
  CHECK(body.at("stream").get<bool>() == true);
  REQUIRE(body.at("tools").size() == 1u);
  REQUIRE(body.at("messages").size() == 4u);

  // User multimodal content parts.
  const auto& u_content = body.at("messages")[1].at("content");
  REQUIRE(u_content.is_array());
  REQUIRE(u_content.size() == 3u);
  CHECK(u_content[0].at("type").get<std::string>() == "text");
  CHECK(u_content[1].at("image_url").at("url").get<std::string>() == "data:image/png;base64,YWJj");
  CHECK(u_content[2].at("image_url").at("url").get<std::string>() == "data:image/jpeg;base64,ZGVm");

  // Assistant tool_calls & matching tool_call_id on tool message.
  const auto& asst_msg = body.at("messages")[2];
  CHECK(asst_msg.at("content").is_null());
  REQUIRE(asst_msg.at("tool_calls").size() == 1u);
  const std::string call_id = asst_msg.at("tool_calls")[0].at("id").get<std::string>();
  CHECK(asst_msg.at("tool_calls")[0].at("function").at("name").get<std::string>() == "web_search");
  CHECK(asst_msg.at("tool_calls")[0].at("function").at("arguments").get<std::string>() ==
        R"({"query":"weather"})");

  const auto& tool_msg = body.at("messages")[3];
  CHECK(tool_msg.at("role").get<std::string>() == "tool");
  CHECK(tool_msg.at("tool_call_id").get<std::string>() == call_id);
  CHECK(tool_msg.at("name").get<std::string>() == "web_search");
}

TEST_CASE("openai::SseChatAccumulator streams content, reasoning, and fragmented tool calls") {
  openai::SseChatAccumulator acc;

  auto ignore_comment = acc.push_line(": keep-alive");
  REQUIRE(ignore_comment.is_ok());
  CHECK(ignore_comment.value().content_delta.empty());

  auto c1 = acc.push_line(
      R"(data: {"choices":[{"delta":{"reasoning_content":"Thinking...","content":"Hello "}}]})");
  REQUIRE(c1.is_ok());
  CHECK(c1.value().thinking_delta == "Thinking...");
  CHECK(c1.value().content_delta == "Hello ");
  CHECK(!c1.value().done);

  auto c2 = acc.push_line(
      R"(data: {"choices":[{"delta":{"content":"world!","tool_calls":[{"index":0,"id":"call_1","type":"function","function":{"name":"web_search","arguments":"{\"query\":"}}]}}]})");
  REQUIRE(c2.is_ok());
  CHECK(c2.value().content_delta == "world!");

  auto c3 = acc.push_line(
      R"(data: {"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"\"cpp20\"}"}}]}}]})");
  REQUIRE(c3.is_ok());

  auto done = acc.push_line("data: [DONE]");
  REQUIRE(done.is_ok());
  CHECK(done.value().done);
  CHECK(acc.saw_done());

  auto tcs = acc.finalize_tool_calls();
  REQUIRE(tcs.is_ok());
  REQUIRE(tcs.value().size() == 1u);
  CHECK(tcs.value()[0].function.name == "web_search");
  CHECK(tcs.value()[0].function.arguments.at("query").get<std::string>() == "cpp20");
}

TEST_CASE("OpenAI-compatible image-only replies and streamed images") {
  const auto result = openai::parse_non_stream_response(
      R"({"choices":[{"message":{"content":[{"type":"image_url","image_url":{"url":"data:image/png;base64,AAAA"}}]}}]})");
  REQUIRE(result.is_ok());
  CHECK(result.value().content == "\n![Image](data:image/png;base64,AAAA)\n");
  openai::SseChatAccumulator acc;
  const auto chunk = acc.push_line(
      R"(data: {"choices":[{"delta":{"images":[{"image_url":{"url":"https://example.org/image.png"}}]}}]})");
  REQUIRE(chunk.is_ok());
  CHECK(chunk.value().content_delta == "\n![Image](https://example.org/image.png)\n");
}

TEST_CASE("openai::parse_non_stream_response handles text, reasoning, tools, and errors") {
  const auto ok = openai::parse_non_stream_response(R"({
    "choices": [{
      "message": {
        "role": "assistant",
        "content": "Answer text.",
        "reasoning_content": "Step 1",
        "tool_calls": [{
          "id": "call_1",
          "type": "function",
          "function": {"name": "read_webpage", "arguments": "{\"url\":\"https://example.com\"}"}
        }]
      }
    }]
  })");
  REQUIRE(ok.is_ok());
  CHECK(ok.value().content == "Answer text.");
  REQUIRE(ok.value().thinking.has_value());
  CHECK(*ok.value().thinking == "Step 1");
  REQUIRE(ok.value().tool_calls.size() == 1u);
  CHECK(ok.value().tool_calls[0].function.name == "read_webpage");
  CHECK(ok.value().tool_calls[0].function.arguments.at("url").get<std::string>() ==
        "https://example.com");

  const auto err = openai::parse_non_stream_response(R"({"error":{"message":"Quota exceeded"}})");
  REQUIRE(err.is_err());
  CHECK(err.error().message == "Quota exceeded");

  CHECK(openai::parse_non_stream_response("{bad").is_err());
}

TEST_CASE("openai::map_http_status_error extracts server message and handles auth/404/429") {
  const auto auth =
      openai::map_http_status_error(401, R"({"error":{"message":"Incorrect API key"}})");
  CHECK(auth.message.find("401") != std::string::npos);
  CHECK(auth.message.find("Incorrect API key") != std::string::npos);

  const auto not_found = openai::map_http_status_error(404, "");
  CHECK(not_found.message.find("404") != std::string::npos);

  const auto fastapi_detail = openai::map_http_status_error(503, R"({"detail":"Backend busy"})");
  CHECK(fastapi_detail.message == "Backend busy");

  const auto rate = openai::map_http_status_error(429, "");
  CHECK(rate.message.find("429") != std::string::npos);
}

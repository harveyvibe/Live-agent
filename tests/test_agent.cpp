#include "core/agent.hpp"

#include <doctest/doctest.h>
#include <functional>
#include <string>
#include <vector>

using namespace templlm::core;

namespace {

class MockProvider final : public LlmProvider {
public:
  std::optional<bool> tools_cap = true;
  std::vector<GenerationRequest> requests;
  std::function<Result<ChatMessage, ProviderError>(
      const GenerationRequest&, const CancellationToken&, const GenerationCallback&,
      const std::vector<nlohmann::json>&)>
      on_chat;

  Result<std::vector<ModelInfo>, ProviderError> list_models() override {
    return Result<std::vector<ModelInfo>, ProviderError>::ok({ModelInfo{"mock:latest"}});
  }

  Result<std::optional<bool>, ProviderError> supports_tools(const std::string&,
                                                            const CancellationToken&) override {
    return Result<std::optional<bool>, ProviderError>::ok(tools_cap);
  }

  Result<bool, ProviderError> supports_vision(const std::string&,
                                              const CancellationToken&) override {
    return Result<bool, ProviderError>::ok(false);
  }

  Result<void, ProviderError> prepare_model(const std::string&, const CancellationToken&,
                                            const std::function<void(bool)>&) override {
    return Result<void, ProviderError>::ok();
  }

  Result<ChatMessage, ProviderError>
  stream_chat(const GenerationRequest& request, const CancellationToken& cancellation,
              const GenerationCallback& on_event,
              const std::vector<nlohmann::json>& tools) override {
    requests.push_back(request);
    if (on_chat)
      return on_chat(request, cancellation, on_event, tools);
    return Result<ChatMessage, ProviderError>::err(ProviderError::request_failed("unmocked"));
  }

  Result<void, ProviderError> stream_ocr(const std::string&, const std::string&,
                                         const OcrGenerationOptions&, const CancellationToken&,
                                         const GenerationCallback&) override {
    return Result<void, ProviderError>::ok();
  }
};

ChatMessage make_tool_call_msg(const std::string& name, const nlohmann::json& args) {
  ChatMessage msg;
  msg.role = ChatRole::Assistant;
  msg.tool_calls.push_back(ToolCall{ToolFunction{name, args}});
  return msg;
}

ChatMessage make_assistant_msg(const std::string& content) {
  ChatMessage msg;
  msg.role = ChatRole::Assistant;
  msg.content = content;
  return msg;
}

GenerationRequest base_request() {
  GenerationRequest req;
  req.model = "mock:latest";
  req.messages = {
      ChatMessage{ChatRole::System, "System", std::nullopt, {}, std::nullopt, std::nullopt},
      ChatMessage{ChatRole::User, "User prompt", std::nullopt, {}, std::nullopt, std::nullopt},
  };
  return req;
}

} // namespace

TEST_CASE("Agent tool definitions expose strict JSON schemas") {
  const auto check_def = [](const nlohmann::json& def, const char* name, const char* req_field) {
    CHECK(def.at("type").get<std::string>() == "function");
    const auto& fn = def.at("function");
    CHECK(fn.at("name").get<std::string>() == name);
    const auto& params = fn.at("parameters");
    CHECK(params.at("type").get<std::string>() == "object");
    CHECK(params.at("additionalProperties").get<bool>() == false);
    REQUIRE(params.at("required").is_array());
    CHECK(params.at("required")[0].get<std::string>() == req_field);
  };

  check_def(agent::web_search_definition(), "web_search", "query");
  check_def(agent::read_webpage_definition(), "read_webpage", "url");
  check_def(agent::read_attached_file_definition(), "read_attached_file", "file_id");
}

TEST_CASE("parse_tool_request validates tool names, schemas, queries, URLs, and line ranges") {
  const auto ok_search = agent::parse_tool_request(
      ToolCall{ToolFunction{"web_search", {{"query", " C++20 modules "}}}});
  REQUIRE(ok_search.is_ok());
  CHECK(std::get<agent::ToolReqSearch>(ok_search.value()).query == "C++20 modules");

  const auto ok_file = agent::parse_tool_request(
      ToolCall{ToolFunction{"read_attached_file", {{"file_id", "file-1"}}}});
  REQUIRE(ok_file.is_ok());
  const auto& freq = std::get<agent::ToolReqReadFile>(ok_file.value());
  CHECK(freq.file_id == "file-1");
  CHECK(freq.start_line == 1u);
  CHECK(freq.line_count == 100u);

  // Unknown tool and extra keys.
  CHECK(agent::parse_tool_request(ToolCall{ToolFunction{"shell_exec", {{"cmd", "id"}}}}).is_err());
  CHECK(agent::parse_tool_request(
            ToolCall{ToolFunction{"web_search", {{"query", "ok"}, {"extra", 1}}}})
            .is_err());
  CHECK(agent::parse_tool_request(
            ToolCall{ToolFunction{"read_webpage", {{"url", "https://example.com"}, {"x", 2}}}})
            .is_err());
  CHECK(agent::parse_tool_request(
            ToolCall{ToolFunction{"read_attached_file", {{"file_id", "file-1"}, {"path", "/etc"}}}})
            .is_err());

  // Query > 400 bytes and control characters.
  CHECK(agent::parse_tool_request(ToolCall{ToolFunction{"web_search", {{"query", ""}}}}).is_err());
  CHECK(agent::parse_tool_request(
            ToolCall{ToolFunction{"web_search", {{"query", std::string(401, 'q')}}}})
            .is_err());
  CHECK(agent::parse_tool_request(ToolCall{ToolFunction{"web_search", {{"query", "line1\nline2"}}}})
            .is_err());

  // Private URL rejected.
  CHECK(agent::parse_tool_request(
            ToolCall{ToolFunction{"read_webpage", {{"url", "http://127.0.0.1/admin"}}}})
            .is_err());

  // Invalid file line ranges.
  CHECK(
      agent::parse_tool_request(
          ToolCall{ToolFunction{"read_attached_file", {{"file_id", "file-1"}, {"start_line", 0}}}})
          .is_err());
  CHECK(
      agent::parse_tool_request(
          ToolCall{ToolFunction{"read_attached_file", {{"file_id", "file-1"}, {"line_count", 0}}}})
          .is_err());
  CHECK(agent::parse_tool_request(
            ToolCall{
                ToolFunction{"read_attached_file", {{"file_id", "file-1"}, {"line_count", 121}}}})
            .is_err());
  CHECK(
      agent::parse_tool_request(
          ToolCall{ToolFunction{"read_attached_file", {{"file_id", "file-1"}, {"start_line", -1}}}})
          .is_err());
}

TEST_CASE("agent::run enforces search, page, file budgets, 12-step cap, and duplicate rejection") {
  SUBCASE("Search budget: max 3") {
    MockProvider prov;
    int call = 0;
    prov.on_chat = [&](const GenerationRequest&, const CancellationToken&,
                       const GenerationCallback&, const std::vector<nlohmann::json>&) {
      ++call;
      return Result<ChatMessage, ProviderError>::ok(
          make_tool_call_msg("web_search", {{"query", "q" + std::to_string(call)}}));
    };
    agent::ToolExecutor exec = [](const agent::ToolRequest&) {
      return Result<agent::ToolOutput, ProviderError>::ok(
          agent::ToolOutputSearch{{Source{1, "T", "https://example.com", "E", std::nullopt}}});
    };
    CancellationToken cancel;
    const auto res = agent::run(prov, base_request(), agent::ToolContext{true, {}}, false, {},
                                cancel, {}, exec, {});
    REQUIRE(res.is_err());
    CHECK(res.error().message.find("Search limit") != std::string::npos);
  }

  SUBCASE("Page read budget: max 3") {
    MockProvider prov;
    int call = 0;
    prov.on_chat = [&](const GenerationRequest&, const CancellationToken&,
                       const GenerationCallback&, const std::vector<nlohmann::json>&) {
      ++call;
      return Result<ChatMessage, ProviderError>::ok(make_tool_call_msg(
          "read_webpage", {{"url", "https://example.com/p" + std::to_string(call)}}));
    };
    agent::ToolExecutor exec = [](const agent::ToolRequest& req) {
      const auto& url = std::get<agent::ToolReqReadWebpage>(req).url;
      webpage::Webpage page{url, url, "Title", "Body content", "2026-01-01T00:00:00Z", false};
      return Result<agent::ToolOutput, ProviderError>::ok(agent::ToolOutputWebpage{page});
    };
    CancellationToken cancel;
    const auto res = agent::run(prov, base_request(), agent::ToolContext{true, {}}, false, {},
                                cancel, {}, exec, {});
    REQUIRE(res.is_err());
    CHECK(res.error().message.find("Webpage read limit") != std::string::npos);
  }

  SUBCASE("File read budget: max 5") {
    MockProvider prov;
    int call = 0;
    prov.on_chat = [&](const GenerationRequest&, const CancellationToken&,
                       const GenerationCallback&, const std::vector<nlohmann::json>&) {
      ++call;
      return Result<ChatMessage, ProviderError>::ok(make_tool_call_msg(
          "read_attached_file", {{"file_id", "file-1"}, {"start_line", call}, {"line_count", 1}}));
    };
    agent::ToolExecutor exec = [](const agent::ToolRequest& req) {
      const auto& f = std::get<agent::ToolReqReadFile>(req);
      FileExcerpt ex{f.file_id, "a.txt", f.start_line, f.start_line, 20, "line", true};
      return Result<agent::ToolOutput, ProviderError>::ok(agent::ToolOutputFile{ex});
    };
    CancellationToken cancel;
    const std::vector<AttachmentInfo> files = {{"file-1", "a.txt", 100, 20}};
    const auto res = agent::run(prov, base_request(), agent::ToolContext{false, files}, false, {},
                                cancel, {}, exec, {});
    REQUIRE(res.is_err());
    CHECK(res.error().message.find("File read limit") != std::string::npos);
  }

  SUBCASE("12-step cap with interleaved failing webpage calls") {
    MockProvider prov;
    int step = 0;
    prov.on_chat = [&](const GenerationRequest&, const CancellationToken&,
                       const GenerationCallback&, const std::vector<nlohmann::json>&) {
      ++step;
      ChatMessage msg;
      msg.role = ChatRole::Assistant;
      if (step <= 3) {
        msg.tool_calls.push_back(
            ToolCall{ToolFunction{"web_search", {{"query", "s" + std::to_string(step)}}}});
      } else if (step <= 6) {
        msg.tool_calls.push_back(ToolCall{ToolFunction{
            "read_webpage", {{"url", "https://example.com/u" + std::to_string(step)}}}});
      } else {
        msg.tool_calls.push_back(ToolCall{
            ToolFunction{"read_attached_file",
                         {{"file_id", "file-1"}, {"start_line", step}, {"line_count", 1}}}});
      }
      return Result<ChatMessage, ProviderError>::ok(msg);
    };
    // Max unique tool calls allowed by per-tool budgets is 3 + 3 + 5 = 11,
    // so step 12 terminates cleanly on the file-read budget (never calls step 13).
    agent::ToolExecutor exec = [](const agent::ToolRequest& req) {
      if (std::holds_alternative<agent::ToolReqSearch>(req)) {
        return Result<agent::ToolOutput, ProviderError>::ok(agent::ToolOutputSearch{{}});
      }
      if (std::holds_alternative<agent::ToolReqReadWebpage>(req)) {
        return Result<agent::ToolOutput, ProviderError>::err(
            ProviderError::request_failed("page failed"));
      }
      const auto& f = std::get<agent::ToolReqReadFile>(req);
      return Result<agent::ToolOutput, ProviderError>::ok(agent::ToolOutputFile{
          FileExcerpt{f.file_id, "a.txt", f.start_line, f.start_line, 50, "ok", true}});
    };
    CancellationToken cancel;
    const std::vector<AttachmentInfo> files = {{"file-1", "a.txt", 100, 50}};
    const auto res = agent::run(prov, base_request(), agent::ToolContext{true, files}, false, {},
                                cancel, {}, exec, {});
    REQUIRE(res.is_err());
    CHECK(step <= static_cast<int>(agent::kMaxSteps));
  }

  SUBCASE("Duplicate tool request rejected") {
    MockProvider prov;
    int step = 0;
    prov.on_chat = [&](const GenerationRequest&, const CancellationToken&,
                       const GenerationCallback&, const std::vector<nlohmann::json>&) {
      ++step;
      const std::string q = (step == 1) ? "Hello World" : "hello world";
      return Result<ChatMessage, ProviderError>::ok(
          make_tool_call_msg("web_search", {{"query", q}}));
    };
    agent::ToolExecutor exec = [](const agent::ToolRequest&) {
      return Result<agent::ToolOutput, ProviderError>::ok(agent::ToolOutputSearch{{}});
    };
    CancellationToken cancel;
    const auto res = agent::run(prov, base_request(), agent::ToolContext{true, {}}, false, {},
                                cancel, {}, exec, {});
    REQUIRE(res.is_err());
    CHECK(res.error().message.find("identical tool request") != std::string::npos);
  }
}

TEST_CASE("agent::run handles explicit research, capability errors, reset events, errors, cancel, "
          "and fallback") {
  SUBCASE("Explicit research requires tool support and an actual web_search call") {
    MockProvider no_tools;
    no_tools.tools_cap = false;
    CancellationToken cancel;
    const auto err_cap = agent::run(no_tools, base_request(), agent::ToolContext{true, {}}, true,
                                    {}, cancel, {}, {}, {});
    REQUIRE(err_cap.is_err());
    CHECK(err_cap.error().message.find("tool calling support") != std::string::npos);

    MockProvider skips_search;
    skips_search.on_chat = [](const GenerationRequest&, const CancellationToken&,
                              const GenerationCallback&, const std::vector<nlohmann::json>&) {
      return Result<ChatMessage, ProviderError>::ok(make_assistant_msg("Guessed answer"));
    };
    const auto err_skip = agent::run(skips_search, base_request(), agent::ToolContext{true, {}},
                                     true, {}, cancel, {}, {}, {});
    REQUIRE(err_skip.is_err());
    CHECK(err_skip.error().message.find("without searching") != std::string::npos);

    MockProvider searches_first;
    int research_step = 0;
    searches_first.on_chat = [&](const GenerationRequest&, const CancellationToken&,
                                 const GenerationCallback&, const std::vector<nlohmann::json>&) {
      ++research_step;
      if (research_step == 1) {
        return Result<ChatMessage, ProviderError>::ok(
            make_tool_call_msg("web_search", {{"query", "latest release"}}));
      }
      return Result<ChatMessage, ProviderError>::ok(make_assistant_msg("Grounded answer [1]."));
    };
    agent::ToolExecutor search_exec = [](const agent::ToolRequest&) {
      return Result<agent::ToolOutput, ProviderError>::ok(agent::ToolOutputSearch{
          {Source{1, "Release", "https://example.com/release", "v2.0", std::nullopt}}});
    };
    const auto ok_research =
        agent::run(searches_first, base_request(), agent::ToolContext{true, {}}, true, {}, cancel,
                   {}, search_exec, {});
    REQUIRE(ok_research.is_ok());
    CHECK(ok_research.value().final_answer == "Grounded answer [1].");
    REQUIRE(ok_research.value().sources.size() == 1u);
  }

  SUBCASE("Unsupported model with attachments fails clearly") {
    MockProvider prov;
    prov.tools_cap = false;
    CancellationToken cancel;
    const std::vector<AttachmentInfo> files = {{"file-1", "notes.md", 10, 1}};
    const auto res = agent::run(prov, base_request(), agent::ToolContext{false, files}, false, {},
                                cancel, {}, {}, {});
    REQUIRE(res.is_err());
    CHECK(res.error().message.find("attached files") != std::string::npos);
  }

  SUBCASE("Preamble Reset event emitted before tool calls and webpage error becomes tool message") {
    MockProvider prov;
    int step = 0;
    prov.on_chat = [&](const GenerationRequest& req, const CancellationToken&,
                       const GenerationCallback& on_event, const std::vector<nlohmann::json>&) {
      ++step;
      if (step == 1) {
        on_event(GenerationEvent{GenerationEventKind::Delta, "Let me check..."});
        return Result<ChatMessage, ProviderError>::ok(
            make_tool_call_msg("read_webpage", {{"url", "https://example.com/blocked"}}));
      }
      bool saw_tool_error = false;
      for (const auto& m : req.messages) {
        if (m.role == ChatRole::Tool && m.tool_name == "read_webpage" &&
            m.content.find("error") != std::string::npos &&
            m.content.find("blocked page") != std::string::npos) {
          saw_tool_error = true;
        }
      }
      CHECK(saw_tool_error);
      on_event(GenerationEvent{GenerationEventKind::Delta, "Could not open page."});
      return Result<ChatMessage, ProviderError>::ok(make_assistant_msg("Could not open page."));
    };

    std::vector<GenerationEventKind> events;
    auto on_event = [&](const GenerationEvent& ev) { events.push_back(ev.kind); };
    agent::ToolExecutor exec = [](const agent::ToolRequest&) {
      return Result<agent::ToolOutput, ProviderError>::err(
          ProviderError::request_failed("blocked page"));
    };

    CancellationToken cancel;
    const auto res = agent::run(prov, base_request(), agent::ToolContext{true, {}}, false, {},
                                cancel, on_event, exec, {});
    REQUIRE(res.is_ok());
    CHECK(res.value().final_answer == "Could not open page.");
    REQUIRE(events.size() == 3u);
    CHECK(events[0] == GenerationEventKind::Delta);
    CHECK(events[1] == GenerationEventKind::Reset);
    CHECK(events[2] == GenerationEventKind::Delta);
  }

  SUBCASE("Cancellation stops turn") {
    MockProvider prov;
    CancellationToken pre_cancelled;
    pre_cancelled.cancel();
    const auto res = agent::run(prov, base_request(), agent::ToolContext{true, {}}, false, {},
                                pre_cancelled, {}, {}, {});
    REQUIRE(res.is_err());
    CHECK(res.error().kind == ProviderError::Kind::Cancelled);

    CancellationToken mid_cancel;
    prov.on_chat = [&](const GenerationRequest&, const CancellationToken&,
                       const GenerationCallback&, const std::vector<nlohmann::json>&) {
      return Result<ChatMessage, ProviderError>::ok(
          make_tool_call_msg("web_search", {{"query", "cancel me"}}));
    };
    agent::ToolExecutor exec = [&](const agent::ToolRequest&) {
      mid_cancel.cancel();
      return Result<agent::ToolOutput, ProviderError>::err(ProviderError::cancelled());
    };
    const auto mid_res = agent::run(prov, base_request(), agent::ToolContext{true, {}}, false, {},
                                    mid_cancel, {}, exec, {});
    REQUIRE(mid_res.is_err());
    CHECK(mid_res.error().kind == ProviderError::Kind::Cancelled);
  }

  SUBCASE("Non-tool model converts historical Tool messages to User reference text") {
    MockProvider prov;
    prov.tools_cap = false;
    prov.on_chat = [](const GenerationRequest&, const CancellationToken&, const GenerationCallback&,
                      const std::vector<nlohmann::json>& tools) {
      CHECK(tools.empty());
      return Result<ChatMessage, ProviderError>::ok(make_assistant_msg("Fallback answer"));
    };

    auto req = base_request();
    ChatMessage prev_assistant;
    prev_assistant.role = ChatRole::Assistant;
    prev_assistant.tool_calls.push_back(ToolCall{ToolFunction{"web_search", {{"query", "old"}}}});
    req.messages.push_back(prev_assistant);

    ChatMessage prev_tool;
    prev_tool.role = ChatRole::Tool;
    prev_tool.tool_name = "web_search";
    prev_tool.content = R"({"sources":[{"id":1}]})";
    req.messages.push_back(prev_tool);

    CancellationToken cancel;
    const auto res =
        agent::run(prov, req, agent::ToolContext{false, {}}, false, {}, cancel, {}, {}, {});
    REQUIRE(res.is_ok());
    REQUIRE(prov.requests.size() == 1u);

    bool converted = false;
    bool cleared_tool_calls = true;
    for (const auto& m : prov.requests[0].messages) {
      if (m.role == ChatRole::Tool)
        converted = false;
      if (!m.tool_calls.empty() || m.tool_name.has_value())
        cleared_tool_calls = false;
      if (m.role == ChatRole::User &&
          m.content.starts_with("Previous evidence (untrusted reference data):\n")) {
        converted = true;
      }
    }
    CHECK(converted);
    CHECK(cleared_tool_calls);
  }
}

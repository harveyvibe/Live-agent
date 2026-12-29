#include "core/prompt.hpp"

#include "core/templates.hpp"
#include "core/utf8.hpp"

namespace templlm::core {

std::size_t ChatMessage::context_bytes() const {
  std::size_t total = content.size();
  if (thinking.has_value())
    total += thinking->size();
  if (tool_name.has_value())
    total += tool_name->size();
  for (const auto& call : tool_calls) {
    total += call.function.name.size();
    total += call.function.arguments.dump().size();
  }
  return total;
}

Result<std::vector<ChatMessage>> build_voice_prompt(std::string_view user_text,
                                                    std::string_view custom_system_prompt,
                                                    std::string_view skills_catalog) {
  const std::string_view trimmed_user = utf8::trim_ascii(user_text);
  if (trimmed_user.empty()) {
    return Result<std::vector<ChatMessage>>::err("Say something to start a voice conversation.");
  }

  const std::string_view trimmed_custom = utf8::trim_ascii(custom_system_prompt);
  ChatMessage system_msg;
  system_msg.role = ChatRole::System;
  system_msg.content = trimmed_custom.empty() ? templates::text(templates::TemplateId::Voice)
                                              : std::string(trimmed_custom);

  const std::string_view trimmed_skills = utf8::trim_ascii(skills_catalog);
  if (!trimmed_skills.empty()) {
    system_msg.content.append("\n\n");
    system_msg.content.append(trimmed_skills);
  }

  ChatMessage user_msg;
  user_msg.role = ChatRole::User;
  user_msg.content = std::string(trimmed_user);

  return Result<std::vector<ChatMessage>>::ok({std::move(system_msg), std::move(user_msg)});
}

std::string to_string(ChatRole role) {
  switch (role) {
  case ChatRole::System:
    return "system";
  case ChatRole::User:
    return "user";
  case ChatRole::Assistant:
    return "assistant";
  case ChatRole::Tool:
    return "tool";
  }
  return "user";
}

void to_json(nlohmann::json& j, const ChatMessage& m) {
  j = nlohmann::json{{"role", to_string(m.role)}, {"content", m.content}};
  if (m.images.has_value()) {
    j["images"] = *m.images;
  }
  if (!m.tool_calls.empty()) {
    nlohmann::json calls = nlohmann::json::array();
    for (const auto& tc : m.tool_calls) {
      calls.push_back(
          {{"function", {{"name", tc.function.name}, {"arguments", tc.function.arguments}}}});
    }
    j["tool_calls"] = std::move(calls);
  }
  if (m.tool_name.has_value()) {
    j["tool_name"] = *m.tool_name;
  }
  if (m.thinking.has_value()) {
    j["thinking"] = *m.thinking;
  }
}

void from_json(const nlohmann::json& j, ChatMessage& m) {
  m = ChatMessage{};
  if (j.contains("role") && j.at("role").is_string()) {
    const std::string r = j.at("role").get<std::string>();
    if (r == "system") {
      m.role = ChatRole::System;
    } else if (r == "assistant") {
      m.role = ChatRole::Assistant;
    } else if (r == "tool") {
      m.role = ChatRole::Tool;
    } else {
      m.role = ChatRole::User;
    }
  }
  if (j.contains("content") && j.at("content").is_string()) {
    m.content = j.at("content").get<std::string>();
  }
  if (j.contains("images") && j.at("images").is_array()) {
    std::vector<std::string> imgs;
    for (const auto& item : j.at("images")) {
      if (item.is_string())
        imgs.push_back(item.get<std::string>());
    }
    m.images = std::move(imgs);
  }
  if (j.contains("tool_calls") && j.at("tool_calls").is_array()) {
    for (const auto& item : j.at("tool_calls")) {
      if (!item.contains("function") || !item.at("function").is_object())
        continue;
      const auto& fn = item.at("function");
      ToolCall tc;
      if (fn.contains("name") && fn.at("name").is_string()) {
        tc.function.name = fn.at("name").get<std::string>();
      }
      if (fn.contains("arguments")) {
        tc.function.arguments = fn.at("arguments");
      }
      m.tool_calls.push_back(std::move(tc));
    }
  }
  if (j.contains("tool_name") && j.at("tool_name").is_string()) {
    m.tool_name = j.at("tool_name").get<std::string>();
  }
  if (j.contains("thinking") && j.at("thinking").is_string()) {
    m.thinking = j.at("thinking").get<std::string>();
  }
}

} // namespace templlm::core

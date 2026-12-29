#pragma once

#include "core/result.hpp"

#include <cstddef>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace templlm::core {

enum class ChatRole { System, User, Assistant, Tool };

struct ToolFunction {
  std::string name;
  nlohmann::json arguments = nlohmann::json::object();
  bool operator==(const ToolFunction& other) const = default;
};

struct ToolCall {
  ToolFunction function;
  bool operator==(const ToolCall& other) const = default;
};

struct ChatMessage {
  ChatRole role = ChatRole::User;
  std::string content;
  std::optional<std::vector<std::string>> images;
  std::vector<ToolCall> tool_calls;
  std::optional<std::string> tool_name;
  std::optional<std::string> thinking;

  [[nodiscard]] std::size_t context_bytes() const;
  bool operator==(const ChatMessage& other) const = default;
};

// Builds a minimal-token incognito voice conversation prompt with optional custom persona and
// on-demand skills catalog (0 extra tokens when skills_catalog is empty).
[[nodiscard]] Result<std::vector<ChatMessage>>
build_voice_prompt(std::string_view user_text, std::string_view custom_system_prompt = {},
                   std::string_view skills_catalog = {});

[[nodiscard]] std::string to_string(ChatRole role);
void to_json(nlohmann::json& j, const ChatMessage& m);
void from_json(const nlohmann::json& j, ChatMessage& m);

} // namespace templlm::core

#pragma once

#include "core/attachments.hpp"
#include "core/prompt.hpp"
#include "core/result.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace templlm::core {

inline constexpr std::size_t kMaxConversationContextBytes = 24000;
inline constexpr std::size_t kMaxConversationTurns = 24;

struct Source {
  std::size_t id = 0;
  std::string title;
  std::string url;
  std::string excerpt;
  std::optional<std::string> published_at;

  bool operator==(const Source& other) const = default;
};

struct TurnIdentity {
  std::uint64_t conversation_id = 0;
  std::uint64_t turn_id = 0;
  bool operator==(const TurnIdentity& other) const = default;
};

class Conversation {
public:
  void reset(std::uint64_t conversation_id);

  [[nodiscard]] std::uint64_t id() const noexcept { return conversation_id_; }
  [[nodiscard]] bool is_busy() const noexcept { return pending_.has_value(); }
  [[nodiscard]] const std::vector<ChatMessage>& messages() const noexcept { return messages_; }
  [[nodiscard]] const std::vector<Source>& sources() const noexcept { return sources_; }
  [[nodiscard]] Attachments& attachments() noexcept { return attachments_; }
  [[nodiscard]] const Attachments& attachments() const noexcept { return attachments_; }

  [[nodiscard]] Result<std::vector<ChatMessage>>
  begin(TurnIdentity identity, std::optional<std::vector<ChatMessage>> initial_messages,
        std::optional<std::string> followup_text,
        std::optional<std::string> pending_image = std::nullopt);

  [[nodiscard]] Result<void> ground_pending(TurnIdentity identity,
                                            std::vector<ChatMessage> prepared_messages,
                                            std::vector<Source> new_sources);

  // Returns true if identity matched the active pending turn.
  // Empty or nullopt reply discards the turn without poisoning history.
  bool finish(TurnIdentity identity, std::optional<std::string> assistant_reply);

private:
  struct PendingTurn {
    TurnIdentity identity;
    std::vector<ChatMessage> messages;
    std::vector<Source> sources;
    bool is_initial = false;
  };

  [[nodiscard]] std::size_t total_context_bytes(const std::vector<ChatMessage>& msgs) const;

  std::uint64_t conversation_id_ = 0;
  std::size_t completed_turns_ = 0;
  std::vector<ChatMessage> messages_;
  std::vector<Source> sources_;
  Attachments attachments_;
  std::optional<PendingTurn> pending_;
};

void to_json(nlohmann::json& j, const Source& s);
void from_json(const nlohmann::json& j, Source& s);

} // namespace templlm::core

#include "core/conversation.hpp"

#include "core/utf8.hpp"

namespace snippet::core {

void Conversation::reset(std::uint64_t conversation_id) {
  conversation_id_ = conversation_id;
  completed_turns_ = 0;
  messages_.clear();
  sources_.clear();
  attachments_.clear();
  pending_.reset();
}

std::size_t Conversation::total_context_bytes(const std::vector<ChatMessage>& msgs) const {
  std::size_t total = 0;
  for (const auto& m : msgs) {
    total += m.context_bytes();
  }
  return total;
}

Result<std::vector<ChatMessage>>
Conversation::begin(TurnIdentity identity, std::optional<std::vector<ChatMessage>> initial_messages,
                    std::optional<std::string> followup_text,
                    std::optional<std::string> pending_image) {
  if (identity.conversation_id != conversation_id_) {
    return Result<std::vector<ChatMessage>>::err("This conversation was replaced.");
  }
  if (pending_.has_value()) {
    return Result<std::vector<ChatMessage>>::err("Wait for the current response to finish.");
  }

  PendingTurn next;
  next.identity = identity;
  next.sources = sources_;

  if (initial_messages.has_value()) {
    if (!messages_.empty()) {
      return Result<std::vector<ChatMessage>>::err("A conversation is already active.");
    }
    if (initial_messages->empty()) {
      return Result<std::vector<ChatMessage>>::err("Cannot start an empty conversation.");
    }
    next.messages = std::move(*initial_messages);
    next.is_initial = true;
    if (pending_image.has_value() && next.messages.size() >= 2) {
      next.messages.back().images = std::vector<std::string>{*pending_image};
    }
  } else {
    if (messages_.empty()) {
      return Result<std::vector<ChatMessage>>::err(
          "Finish an initial response before asking a follow-up.");
    }
    if (completed_turns_ >= kMaxConversationTurns) {
      return Result<std::vector<ChatMessage>>::err(
          "Conversation limit reached. Start a new conversation to continue.");
    }
    if (!followup_text.has_value() || utf8::trim_ascii(*followup_text).empty()) {
      return Result<std::vector<ChatMessage>>::err("Enter a follow-up question.");
    }
    next.messages = messages_;
    ChatMessage user_msg;
    user_msg.role = ChatRole::User;
    user_msg.content = *followup_text;
    if (pending_image.has_value()) {
      user_msg.images = std::vector<std::string>{*pending_image};
    }
    next.messages.push_back(std::move(user_msg));
    next.is_initial = false;
  }

  if (total_context_bytes(next.messages) > kMaxConversationContextBytes) {
    return Result<std::vector<ChatMessage>>::err(
        "This conversation is too long. Start a new conversation to continue.");
  }

  auto snapshot = next.messages;
  pending_ = std::move(next);
  return Result<std::vector<ChatMessage>>::ok(std::move(snapshot));
}

Result<void> Conversation::ground_pending(TurnIdentity identity,
                                          std::vector<ChatMessage> prepared_messages,
                                          std::vector<Source> new_sources) {
  if (!pending_.has_value() || pending_->identity != identity) {
    return Result<void>::err("This turn is no longer active.");
  }
  pending_->messages = std::move(prepared_messages);
  pending_->sources = std::move(new_sources);
  return Result<void>::ok();
}

bool Conversation::finish(TurnIdentity identity, std::optional<std::string> assistant_reply) {
  if (!pending_.has_value() || pending_->identity != identity) {
    return false;
  }
  PendingTurn completed = std::move(*pending_);
  pending_.reset();

  if (!assistant_reply.has_value() || utf8::trim_ascii(*assistant_reply).empty()) {
    return true;
  }

  ChatMessage reply_msg;
  reply_msg.role = ChatRole::Assistant;
  reply_msg.content = std::move(*assistant_reply);
  completed.messages.push_back(std::move(reply_msg));

  messages_ = std::move(completed.messages);
  sources_ = std::move(completed.sources);
  ++completed_turns_;
  return true;
}

void to_json(nlohmann::json& j, const Source& s) {
  j = nlohmann::json{
      {"id", s.id},
      {"title", s.title},
      {"url", s.url},
      {"excerpt", s.excerpt},
      {"publishedAt",
       s.published_at.has_value() ? nlohmann::json(*s.published_at) : nlohmann::json(nullptr)},
  };
}

void from_json(const nlohmann::json& j, Source& s) {
  s = Source{};
  if (!j.is_object())
    return;
  if (j.contains("id") && j.at("id").is_number_unsigned())
    s.id = j.at("id").get<std::size_t>();
  if (j.contains("title") && j.at("title").is_string())
    s.title = j.at("title").get<std::string>();
  if (j.contains("url") && j.at("url").is_string())
    s.url = j.at("url").get<std::string>();
  if (j.contains("excerpt") && j.at("excerpt").is_string()) {
    s.excerpt = j.at("excerpt").get<std::string>();
  }
  if (j.contains("publishedAt") && j.at("publishedAt").is_string()) {
    s.published_at = j.at("publishedAt").get<std::string>();
  }
}

} // namespace snippet::core

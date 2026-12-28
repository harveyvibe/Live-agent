#pragma once

#include <chrono>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace snippet::core {

class TimingTrace {
public:
  TimingTrace() = default;
  TimingTrace(std::string output_path, std::string request_id, std::string model);

  [[nodiscard]] bool enabled() const noexcept { return state_ != nullptr; }

  void mark(const std::string& name, nlohmann::json detail = nlohmann::json::object()) const;
  void ollama_metrics(const std::string& stage, const nlohmann::json& chunk) const;
  void finish(const std::string& status) const;

  class Span {
  public:
    Span(const TimingTrace& trace, std::string name);
    ~Span();

    Span(const Span&) = delete;
    Span& operator=(const Span&) = delete;
    Span(Span&& other) noexcept;
    Span& operator=(Span&&) = delete;

    void finish();

  private:
    std::shared_ptr<void> state_;
    std::string name_;
    std::chrono::steady_clock::time_point start_;
    bool completed_ = false;
    bool moved_ = false;
  };

  [[nodiscard]] Span span(std::string name) const;

private:
  struct State {
    std::string path;
    std::chrono::steady_clock::time_point start;
    std::mutex mutex;
    nlohmann::json record;
    bool finished = false;
  };

  static void mark_state(const std::shared_ptr<State>& state, const std::string& name,
                         nlohmann::json detail);

  std::shared_ptr<State> state_;
};

} // namespace snippet::core

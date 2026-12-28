#include "core/timing.hpp"

#include <fstream>

namespace snippet::core {

TimingTrace::TimingTrace(std::string output_path, std::string request_id, std::string model) {
  auto st = std::make_shared<State>();
  st->path = std::move(output_path);
  st->start = std::chrono::steady_clock::now();
  const auto unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
  st->record = {
      {"schema_version", 1},
      {"request_id", std::move(request_id)},
      {"started_unix_ms", unix_ms},
      {"model", std::move(model)},
      {"status", "running"},
      {"total_ms", 0.0},
      {"events", nlohmann::json::array()},
  };
  state_ = std::move(st);
}

void TimingTrace::mark_state(const std::shared_ptr<State>& state, const std::string& name,
                             nlohmann::json detail) {
  if (!state)
    return;
  std::lock_guard<std::mutex> lock(state->mutex);
  const double at_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - state->start)
          .count();
  state->record["events"].push_back({
      {"name", name},
      {"at_ms", at_ms},
      {"detail", std::move(detail)},
  });
}

void TimingTrace::mark(const std::string& name, nlohmann::json detail) const {
  mark_state(state_, name, std::move(detail));
}

void TimingTrace::ollama_metrics(const std::string& stage, const nlohmann::json& chunk) const {
  if (!state_ || !chunk.is_object())
    return;
  nlohmann::json metrics = nlohmann::json::object();

  const std::pair<const char*, const char*> durations[] = {
      {"total_duration", "total_ms"},
      {"load_duration", "load_ms"},
      {"prompt_eval_duration", "prompt_eval_ms"},
      {"eval_duration", "eval_ms"},
  };
  for (const auto& [src, dst] : durations) {
    if (chunk.contains(src) && chunk.at(src).is_number_unsigned()) {
      const auto ns = chunk.at(src).get<std::uint64_t>();
      metrics[dst] = static_cast<double>(ns) / 1'000'000.0;
    }
  }
  for (const char* field : {"prompt_eval_count", "eval_count"}) {
    if (chunk.contains(field) && chunk.at(field).is_number_unsigned()) {
      metrics[field] = chunk.at(field).get<std::uint64_t>();
    }
  }
  if (chunk.contains("eval_count") && chunk.contains("eval_duration") &&
      chunk.at("eval_count").is_number_unsigned() &&
      chunk.at("eval_duration").is_number_unsigned()) {
    const auto count = chunk.at("eval_count").get<std::uint64_t>();
    const auto ns = chunk.at("eval_duration").get<std::uint64_t>();
    if (ns > 0) {
      metrics["tokens_per_second"] = static_cast<double>(count) * 1e9 / static_cast<double>(ns);
    }
  }

  mark(stage + ".ollama", std::move(metrics));
}

void TimingTrace::finish(const std::string& status) const {
  if (!state_)
    return;
  std::lock_guard<std::mutex> lock(state_->mutex);
  if (state_->finished)
    return;
  state_->finished = true;
  state_->record["status"] = status;
  state_->record["total_ms"] =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - state_->start)
          .count();
  std::ofstream out(state_->path, std::ios::out | std::ios::app | std::ios::binary);
  if (out) {
    const std::string line = state_->record.dump() + "\n";
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
  }
}

TimingTrace::Span TimingTrace::span(std::string name) const {
  return Span(*this, std::move(name));
}

TimingTrace::Span::Span(const TimingTrace& trace, std::string name)
    : state_(trace.state_), name_(std::move(name)), start_(std::chrono::steady_clock::now()) {}

TimingTrace::Span::Span(Span&& other) noexcept
    : state_(std::move(other.state_)), name_(std::move(other.name_)), start_(other.start_),
      completed_(other.completed_), moved_(false) {
  other.moved_ = true;
}

TimingTrace::Span::~Span() {
  if (moved_)
    return;
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
  mark_state(std::static_pointer_cast<State>(state_), name_,
             {{"duration_ms", ms}, {"completed", completed_}});
}

void TimingTrace::Span::finish() {
  completed_ = true;
}

} // namespace snippet::core

#include "core/endpointer.hpp"

#include <doctest/doctest.h>
#include <vector>

using namespace templlm::core::voice;
using Event = Endpointer::Event;

namespace {

constexpr std::uint32_t kChunkMs = 30;

// Speech-like levels: loud syllables with short gaps in which only the room is heard.
double speech(int chunk, double room) {
  return chunk % 8 == 7 ? room : 0.08 + 0.01 * (chunk % 5);
}
double noise(int chunk, double level) {
  return level * (0.9 + 0.05 * (chunk % 5));
}

struct Run {
  int starts = 0;
  int pauses = 0;
  int resumes = 0;
  int discards = 0;
  int ended_after_ms = -1;
};

Run play(Endpointer& endpointer, const std::vector<double>& levels) {
  Run run;
  int elapsed = 0;
  for (const double level : levels) {
    elapsed += static_cast<int>(kChunkMs);
    switch (endpointer.push(level, kChunkMs)) {
    case Event::Start:
      ++run.starts;
      break;
    case Event::Pause:
      ++run.pauses;
      break;
    case Event::Resume:
      ++run.resumes;
      break;
    case Event::Discard:
      ++run.discards;
      break;
    case Event::End:
      run.ended_after_ms = elapsed;
      return run;
    case Event::None:
      break;
    }
  }
  return run;
}

Endpointer::Options live() {
  Endpointer::Options options;
  options.silence_ms = 480;
  options.pause_ms = 200;
  return options;
}

} // namespace

TEST_CASE("an utterance ends soon after the last word, whatever the background noise") {
  for (const double room : {0.0, 0.002, 0.012, 0.02, 0.035}) {
    CAPTURE(room);
    SpeechGate gate;
    Endpointer endpointer(live(), gate);
    std::vector<double> levels;
    for (int i = 0; i < 40; ++i)
      levels.push_back(noise(i, room));
    for (int i = 0; i < 60; ++i)
      levels.push_back(speech(i, room));
    const int speech_end = static_cast<int>(levels.size() * kChunkMs);
    for (int i = 0; i < 200; ++i)
      levels.push_back(noise(i, room));

    const Run run = play(endpointer, levels);
    CHECK(run.ended_after_ms >= speech_end);
    CHECK(run.ended_after_ms <= speech_end + 600);
    CHECK(run.pauses == 1);
  }
}

TEST_CASE("a fan that spins up while the user talks does not keep the microphone open") {
  SpeechGate gate;
  Endpointer endpointer(live(), gate);
  std::vector<double> levels;
  for (int i = 0; i < 40; ++i)
    levels.push_back(noise(i, 0.002));
  for (int i = 0; i < 60; ++i)
    levels.push_back(speech(i, 0.002));
  const int speech_end = static_cast<int>(levels.size() * kChunkMs);
  for (int i = 0; i < 400; ++i)
    levels.push_back(noise(i, 0.03));
  const Run run = play(endpointer, levels);
  CHECK(run.ended_after_ms >= speech_end);
  CHECK(run.ended_after_ms <= speech_end + 3500);
}

TEST_CASE("a click is dropped instead of leaving the turn open") {
  SpeechGate gate;
  Endpointer endpointer(live(), gate);
  std::vector<double> levels(20, 0.002);
  levels.insert(levels.end(), {0.2, 0.1});
  levels.insert(levels.end(), 40, 0.002);
  const Run click = play(endpointer, levels);
  CHECK(click.starts == 1);
  CHECK(click.discards == 1);
  CHECK(click.pauses == 0);
  CHECK(click.ended_after_ms == -1);

  // A short "ừ" right after it is still an answer.
  std::vector<double> yes(6, 0.08);
  yes.insert(yes.end(), 40, 0.002);
  const Run answer = play(endpointer, yes);
  CHECK(answer.starts == 1);
  CHECK(answer.ended_after_ms > 0);
}

TEST_CASE("speech after a pause resumes the same utterance") {
  SpeechGate gate;
  Endpointer endpointer(live(), gate);
  std::vector<double> levels(20, 0.002);
  levels.insert(levels.end(), 20, 0.09);
  levels.insert(levels.end(), 10, 0.002); // 300 ms: a pause, not the end
  levels.insert(levels.end(), 20, 0.09);
  levels.insert(levels.end(), 40, 0.002);
  const Run run = play(endpointer, levels);
  CHECK(run.starts == 1);
  CHECK(run.pauses == 2);
  CHECK(run.resumes == 1);
  CHECK(run.ended_after_ms > 0);
}

TEST_CASE("the noise floor adapts both ways and is remembered between turns") {
  constexpr double kSensitivity = 0.015;
  SpeechGate gate;
  CHECK(gate.threshold(kSensitivity) == doctest::Approx(kSensitivity));

  // A device that is still starting delivers zeros, which say nothing about the room.
  Endpointer starting(live(), gate);
  for (int i = 0; i < 100; ++i)
    CHECK(starting.push(0.0, kChunkMs) == Event::None);
  CHECK(gate.threshold(kSensitivity) == doctest::Approx(kSensitivity));

  for (int i = 0; i < 100; ++i)
    (void)gate.push(0.03, kChunkMs, kSensitivity);
  CHECK(gate.threshold(kSensitivity) > 0.06);
  CHECK_FALSE(Endpointer(live(), gate).push(0.03, kChunkMs) == Event::Start);

  for (int i = 0; i < 100; ++i)
    (void)gate.push(0.001, kChunkMs, kSensitivity);
  CHECK(gate.threshold(kSensitivity) < kSensitivity); // quiet voices get through in a quiet room

  for (int i = 0; i < 100; ++i)
    (void)gate.push(0.5, kChunkMs, kSensitivity);
  CHECK(gate.threshold(kSensitivity) <= 0.12);
}

TEST_CASE("a voice activity model decides what is speech, whatever the loudness") {
  SpeechGate gate;
  Endpointer endpointer({0.015, 480, 150, 200}, gate);
  for (int i = 0; i < 40; ++i) // a loud keyboard
    CHECK(endpointer.push(0.2, 32, 0.05) == Event::None);
  CHECK(endpointer.push(0.004, 32, 0.9) == Event::Start); // a quiet voice
  for (int i = 0; i < 10; ++i)
    CHECK(endpointer.push(0.004, 32, 0.4) == Event::None); // still going on, less certain
  int silent_ms = 0;
  Event last = Event::None;
  while (last != Event::End && silent_ms < 2000) {
    last = endpointer.push(0.2, 32, 0.1); // the noise must not keep the turn open
    silent_ms += 32;
  }
  CHECK(silent_ms == 480);
}

TEST_CASE("the assistant does not interrupt itself, but the user can") {
  EchoGuard guard;
  auto run = [&](double microphone, double playback, bool speech, int chunks) {
    for (int i = 0; i < chunks; ++i) {
      if (guard.push(microphone, playback, speech, 32))
        return true;
    }
    return false;
  };
  SUBCASE("on loudspeakers") {
    guard.begin_reply();
    CHECK_FALSE(run(0.03, 0.1, true, 20));
    CHECK_FALSE(run(0.045, 0.15, true, 100)); // the echo grows with the playback
    CHECK_FALSE(run(0.02, 0.0, true, 5));     // and outlasts it a little
    CHECK_FALSE(run(0.3, 0.1, false, 100));   // a slammed door
    CHECK_FALSE(run(0.15, 0.1, true, 5));     // a cough
    CHECK_FALSE(run(0.03, 0.1, true, 20));
    CHECK(run(0.15, 0.1, true, 10));
  }
  SUBCASE("on quiet loudspeakers in a noisy room") {
    guard.begin_reply();
    CHECK_FALSE(run(0.004, 0.012, true, 10)); // a soft syllable, mostly room noise
    CHECK_FALSE(run(0.004, 0.05, true, 100));
    CHECK(run(0.02, 0.05, true, 10));
  }
  SUBCASE("on headphones a quiet voice is enough") {
    guard.begin_reply();
    CHECK_FALSE(run(0.001, 0.1, false, 20));
    CHECK(run(0.02, 0.1, true, 10));
  }
}

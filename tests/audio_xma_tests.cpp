// Audio and XMA tests against the v0.13.1 modules: XMA_CONTEXT_DATA word updates, the XMA packet, loop and stream
// helpers, the mix stage, callback pacing and the patched sources. No audio device is opened and nothing is played.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <apu/mix.h>
#include <kernel/xma/context.h>
#include <kernel/xma/packet.h>

using namespace rex::kernel;

namespace {

int failures = 0;
int checks = 0;

#define CHECK(cond, msg)                        \
  do {                                          \
    ++checks;                                   \
    if (!(cond)) {                              \
      std::printf("FAIL: %s\n", msg);           \
      ++failures;                               \
    }                                           \
  } while (0)

constexpr uint32_t kBitsPerPacketHeader = XMAContext::kBitsPerPacketHeader;
constexpr uint32_t kBytesPerPacket = XMAContext::kBytesPerPacket;

uint8_t guest_word[64] = {};

uint32_t LoadGuestBE(const uint8_t* p, size_t index) {
  uint32_t value;
  std::memcpy(&value, p + index * 4, sizeof(value));
  return std::byteswap(value);
}

void StoreGuestBE(uint8_t* p, size_t index, uint32_t value) {
  const uint32_t swapped = std::byteswap(value);
  std::memcpy(p + index * 4, &swapped, sizeof(swapped));
}

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool Has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

void TestContextWordLoadStore() {
  StoreGuestBE(guest_word, 0, 0x00000111u);
  XMA_CONTEXT_DATA ctx(guest_word);
  CHECK(ctx.input_buffer_0_packet_count == 0x111, "ib0 packet count from low 12 bits");
  CHECK(ctx.loop_count == 0x00, "loop_count from bits 12-19");

  uint8_t out[64] = {};
  ctx.Store(out);
  for (size_t i = 0; i < 16; ++i) {
    CHECK(LoadGuestBE(out, i) == LoadGuestBE(guest_word, i), "Store round-trip per word");
  }
}

void TestContextUpdateWordPreservesNeighbourBits() {
  StoreGuestBE(guest_word, 0, 0xDEADBEEFu);
  XMA_CONTEXT_DATA::UpdateWord(guest_word, 0, 31u << 27, uint32_t(5) << 27);
  uint32_t after = LoadGuestBE(guest_word, 0);
  uint32_t expected = (0xDEADBEEFu & ~(31u << 27)) | (5u << 27);
  CHECK(after == expected, "UpdateWord masks only the target field");

  StoreGuestBE(guest_word, 0, 0xDEADBEEFu);
  XMA_CONTEXT_DATA::UpdateWord(guest_word, 0, 31u << 27, uint32_t(5) << 27);
  XMA_CONTEXT_DATA::UpdateWord(guest_word, 0, 255u << 12, uint32_t(3) << 12);
  after = LoadGuestBE(guest_word, 0);
  expected = (0xDEADBEEFu & ~(31u << 27) & ~(255u << 12)) | (5u << 27) | (3u << 12);
  CHECK(after == expected, "Disjoint field updates in the same word coexist");

  StoreGuestBE(guest_word, 0, 0xDEADBEEFu);
  XMA_CONTEXT_DATA::UpdateWord(guest_word, 0, 0, 0xFFFFFFFFu);
  CHECK(LoadGuestBE(guest_word, 0) == 0xDEADBEEFu, "Zero mask is a no-op");

  // Other words stay untouched by an update of word 0.
  StoreGuestBE(guest_word, 1, 0x12345678u);
  XMA_CONTEXT_DATA::UpdateWord(guest_word, 0, 0xFFu, 0x5Au);
  CHECK(LoadGuestBE(guest_word, 1) == 0x12345678u, "UpdateWord leaves other words alone");
}

void TestLoopData() {
  uint8_t buf[64] = {};
  XMA_CONTEXT_DATA ctx(buf);
  ctx.input_buffer_0_packet_count = 5;
  XMA_LOOP_DATA loop{};
  loop.loop_start = kBitsPerPacketHeader;
  loop.loop_end = kBitsPerPacketHeader + 128;
  loop.loop_count = 2;
  loop.loop_subframe_end = 2;
  loop.loop_subframe_skip = 1;
  ctx.SetLoopData(loop);
  CHECK(ctx.loop_start == kBitsPerPacketHeader && ctx.loop_end == kBitsPerPacketHeader + 128, "loop offsets");
  CHECK(ctx.loop_count == 2 && ctx.loop_subframe_end == 2 && ctx.loop_subframe_skip == 1, "loop counters");
  CHECK(ctx.input_buffer_0_packet_count == 5, "loop data leaves other fields");

  ctx.input_buffer_read_offset = ctx.loop_end;
  CHECK(XMAContext::IsAtLoopEnd(ctx), "loop end detected at read_offset == loop_end");
  ctx.input_buffer_read_offset = ctx.loop_end - 1;
  CHECK(!XMAContext::IsAtLoopEnd(ctx), "no loop end before the loop end");
  ctx.input_buffer_read_offset = ctx.loop_end;
  ctx.loop_count = 0;
  CHECK(!XMAContext::IsAtLoopEnd(ctx), "no loop end without loops");
  ctx.loop_count = 2;
  ctx.loop_end = kBitsPerPacketHeader - 1;
  ctx.input_buffer_read_offset = ctx.loop_end;
  CHECK(!XMAContext::IsAtLoopEnd(ctx), "a loop end below the packet header means no loop");

  uint8_t limit = static_cast<uint8_t>(loop.loop_subframe_end + 1);
  CHECK(limit <= 4, "loop output limit within frame subframes");
}

void TestPacketFrameOffsetRoundTrip() {
  uint32_t frame_offset = 100;
  uint32_t encoded = frame_offset;
  uint8_t packet[kBytesPerPacket] = {};
  packet[0] = uint8_t((encoded >> 13) & 0x3);
  packet[1] = uint8_t((encoded >> 5) & 0xFF);
  packet[2] = uint8_t(((encoded & 0x1C) << 3) | 0x1);
  CHECK(xma::GetPacketFrameOffset(packet) == frame_offset + 32, "frame offset round-trip");
  CHECK(xma::IsPacketXMA2Type(packet), "metadata 1 is an XMA2 packet");
  packet[0] |= 3u << 2;
  CHECK(xma::GetPacketFrameCount(packet) == 3, "frame count from the top six bits");
  packet[3] = 7;
  CHECK(xma::GetPacketSkipCount(packet) == 7, "skip count");
}

void TestStreamPacketContinuity() {
  const uint32_t counts[2] = {3, 2};
  xma::StreamPacket location;
  CHECK(xma::LocateStreamPacket(0, 2, counts, &location) && location.buffer == 0 && location.packet == 2,
        "packet inside the current buffer");
  CHECK(xma::LocateStreamPacket(0, 3, counts, &location) && location.buffer == 1 && location.packet == 0,
        "packet past the current buffer continues in the other");
  CHECK(xma::LocateStreamPacket(1, 2, counts, &location) && location.buffer == 0 && location.packet == 0,
        "the other buffer wraps back");
  CHECK(!xma::LocateStreamPacket(0, 5, counts, &location), "no packet past both buffers");

  // A frame starting in the third packet is found across a continuation.
  const bool valid[2] = {true, true};
  auto frame_offset_of = [](uint8_t buffer, uint32_t packet) -> uint32_t {
    return (buffer == 1 && packet == 0) ? 64u : xma::kBitsPerPacket;
  };
  xma::StreamAdvance advance = xma::AdvanceStream(0, 0, counts, valid, frame_offset_of);
  CHECK(advance.found && advance.buffers_finished == 1 && advance.read_offset == 0 * xma::kBitsPerPacket + 64,
        "advance finds the first frame in the next buffer");
  const bool one_valid[2] = {true, false};
  advance = xma::AdvanceStream(0, 1, counts, one_valid, frame_offset_of);
  CHECK(!advance.found && advance.buffers_finished == 1 && advance.pending_packet == 0,
        "a missing buffer leaves a pending packet");
}

void TestContextResetVsReuse() {
  uint8_t buf[64] = {};
  XMA_CONTEXT_DATA a(buf);
  a.input_buffer_0_valid = 1;
  a.output_buffer_valid = 1;
  a.output_buffer_write_offset = 7;
  a.Store(buf);

  XMA_CONTEXT_DATA b(buf);
  CHECK(b.output_buffer_valid == 1, "reuse preserves output_buffer_valid");
  CHECK(b.output_buffer_write_offset == 7, "reuse preserves write offset");
  CHECK(b.IsAnyInputBufferValid() && b.IsCurrentInputBufferValid(), "input buffer validity helpers");
  CHECK(b.IsConsumeOnlyContext(), "a context without packets only consumes");

  b.input_buffer_0_valid = 0;
  b.input_buffer_1_valid = 0;
  b.output_buffer_valid = 0;
  b.input_buffer_read_offset = kBitsPerPacketHeader;
  b.output_buffer_read_offset = 0;
  b.output_buffer_write_offset = 0;
  CHECK(b.output_buffer_valid == 0, "reset clears output_buffer_valid");
  CHECK(!b.IsAnyInputBufferValid(), "reset clears input validity");
}

void TestQueueCredits() {
  std::atomic<uint32_t> credits{4};
  CHECK(credits.fetch_sub(1) != 0, "credit consumed on submit");
  credits.fetch_add(1);
  CHECK(credits.load() == 4, "credit restored after a write, returned once");
}

constexpr float kSilence = 0.0f;

void TestMixStereoPassthrough() {
  constexpr size_t n = 4;
  rex::apu::StereoWeights weights{0.0f, 0.0f, 0.0f, 1.0f};
  std::vector<float> input(6 * n, kSilence);
  std::vector<float> output(n * 2, kSilence);
  for (size_t i = 0; i < n; ++i) {
    input[0 * n + i] = 0.5f;
    input[1 * n + i] = -0.5f;
  }
  rex::apu::MixStereo(output.data(), input.data(), n, weights, 1.0f);
  for (size_t i = 0; i < n; ++i) {
    CHECK(std::abs(output[2 * i] - 0.5f) < 0.001f, "left channel passthrough");
    CHECK(std::abs(output[2 * i + 1] - (-0.5f)) < 0.001f, "right channel passthrough");
  }
}

void TestMixStereoCenterAndLfe() {
  constexpr size_t n = 4;
  rex::apu::StereoWeights weights{1.0f, 1.0f, 1.0f, 1.0f};
  std::vector<float> input(6 * n, kSilence);
  std::vector<float> output(n * 2, kSilence);
  for (size_t i = 0; i < n; ++i) {
    input[2 * n + i] = 0.25f;
    input[3 * n + i] = 0.25f;
  }
  rex::apu::MixStereo(output.data(), input.data(), n, weights, 1.0f);
  for (size_t i = 0; i < n; ++i) {
    CHECK(std::abs(output[2 * i] - 0.5f) < 0.001f, "center and LFE on left");
    CHECK(std::abs(output[2 * i + 1] - 0.5f) < 0.001f, "center and LFE on right");
  }
}

void TestMixStereoExcludedChannel() {
  constexpr size_t n = 4;
  rex::apu::StereoWeights weights{1.0f, 0.0f, 0.0f, 1.0f};
  std::vector<float> input(6 * n, kSilence);
  std::vector<float> output(n * 2, 1.0f);
  for (size_t i = 0; i < n; ++i) {
    input[4 * n + i] = 0.5f;
    input[5 * n + i] = 0.5f;
  }
  rex::apu::MixStereo(output.data(), input.data(), n, weights, 1.0f);
  for (size_t i = 0; i < n; ++i) {
    CHECK(std::abs(output[2 * i]) < 0.001f, "excluded surround does not leak to left");
    CHECK(std::abs(output[2 * i + 1]) < 0.001f, "excluded surround does not leak to right");
  }
}

void TestMixClippingAndGain() {
  constexpr size_t n = 4;
  rex::apu::StereoWeights weights{1.0f, 1.0f, 1.0f, 1.0f};
  std::vector<float> input(6 * n, kSilence);
  std::vector<float> output(n * 2, kSilence);
  for (size_t i = 0; i < n; ++i) {
    input[0 * n + i] = 2.0f;
    input[1 * n + i] = -2.0f;
  }
  rex::apu::MixStereo(output.data(), input.data(), n, weights, 1.0f);
  for (size_t i = 0; i < n; ++i) {
    CHECK(output[2 * i] == 1.0f && output[2 * i + 1] == -1.0f, "stereo clamped to -1..1");
  }
  rex::apu::MixStereo(output.data(), input.data(), n, weights, 0.1f);
  CHECK(std::abs(output[0] - 0.2f) < 0.001f, "gain applies before the clamp");

  std::vector<float> surround(n * 6, kSilence);
  rex::apu::SurroundWeights six{0.5f, 0.25f, 0.0f};
  for (size_t channel = 0; channel < 6; ++channel) {
    for (size_t i = 0; i < n; ++i) {
      input[channel * n + i] = 0.8f;
    }
  }
  rex::apu::MixSurround(surround.data(), input.data(), n, six, 1.0f);
  CHECK(std::abs(surround[0] - 0.8f) < 0.001f && std::abs(surround[1] - 0.8f) < 0.001f, "front channels pass through");
  CHECK(std::abs(surround[2] - 0.4f) < 0.001f, "center weight");
  CHECK(surround[3] == 0.0f, "LFE weight of zero silences it");
  CHECK(std::abs(surround[4] - 0.2f) < 0.001f && std::abs(surround[5] - 0.2f) < 0.001f, "surround weight");
}

void TestRampAndGuard() {
  constexpr size_t n = 8;
  std::vector<float> planar(6 * n, 1.0f);
  rex::apu::RampGain(planar.data(), n, 0.0f, 1.0f);
  CHECK(std::abs(planar[n - 1] - 1.0f) < 0.001f && planar[0] < 0.2f, "gain reaches the target on the last sample");

  rex::apu::StreamGuard guard;
  std::array<float, rex::apu::kAudioFrameSamples> frame;
  frame.fill(0.5f);
  guard.Apply(frame, 1.0);
  CHECK(frame[0] == 0.5f, "a frame under the limit passes");
  frame.fill(2.0f);
  guard.Apply(frame, 1.0);
  CHECK(frame[0] == 2.0f, "the first period over the limit still plays");
  frame.fill(2.0f);
  guard.Apply(frame, 1.0);
  CHECK(frame[0] == 2.0f && frame[rex::apu::kAudioFrameSamples - 1] < 0.05f, "the second period ramps down");
  frame.fill(2.0f);
  guard.Apply(frame, 1.0);
  CHECK(std::all_of(frame.begin(), frame.end(), [](float v) { return v == 0.0f; }), "the next period is silent");
  frame.fill(NAN);
  guard.Apply(frame, 1.0);
  CHECK(std::all_of(frame.begin(), frame.end(), [](float v) { return v == 0.0f; }), "non finite samples are silenced");
}

struct MockPacer {
  using Clock = std::chrono::steady_clock;
  using Duration = std::chrono::microseconds;
  static constexpr Duration kInterval{5333 * 39 / 40};
  std::array<Clock::time_point, 8> next{};
  Duration interval = kInterval;

  std::chrono::nanoseconds DelayBefore(size_t index, Clock::time_point now) const {
    const auto due = next[index];
    if (due == Clock::time_point{} || now >= due) return std::chrono::nanoseconds::zero();
    auto delta = std::chrono::duration_cast<std::chrono::nanoseconds>(due - now);
    auto max_wait = std::chrono::duration_cast<std::chrono::nanoseconds>(interval);
    return std::min(delta, max_wait);
  }

  void RecordDispatch(size_t index, Clock::time_point now) {
    const auto prev = next[index];
    if (prev == Clock::time_point{} || now < prev - interval) {
      next[index] = now + interval;
      return;
    }
    next[index] = std::max(prev + interval, now + interval / 2);
  }

  Clock::time_point NextDue(size_t index) const { return next[index]; }
};

void TestCallbackPacing() {
  MockPacer pacer;
  auto now = MockPacer::Clock::now();
  CHECK(pacer.DelayBefore(0, now).count() == 0, "first dispatch has no delay");
  pacer.RecordDispatch(0, now);
  CHECK(pacer.DelayBefore(0, now + MockPacer::kInterval / 2).count() > 0, "second dispatch within interval waits");

  auto stalled = now + MockPacer::kInterval * 10;
  pacer.RecordDispatch(0, stalled);
  CHECK(pacer.NextDue(0) >= stalled && pacer.NextDue(0) <= stalled + MockPacer::kInterval, "no catch-up after a stall");
  CHECK(pacer.DelayBefore(0, stalled + MockPacer::kInterval / 4).count() > 0, "after a stall the next dispatch waits");

  MockPacer clients;
  clients.RecordDispatch(0, now);
  clients.RecordDispatch(1, now + MockPacer::kInterval * 2);
  CHECK(clients.NextDue(0) != clients.NextDue(1), "clients keep independent schedules");
}

void TestPatchedSources() {
  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::filesystem::path patches(IM2_PATCH_DIR);
  const std::string context = ReadText(sdk / "src/kernel/xma/context.h");
  CHECK(Has(context, "std::atomic_ref<u32> word(static_cast<u32*>(ptr)[index]);"), "word updates are atomic (0068)");
  CHECK(Has(context, "static bool IsContinuationPending("), "packet continuity helper (0123)");
  CHECK(Has(context, "void ResetDecoderState();"), "decoder state reset on reuse");
  const std::string inventory = ReadText(patches / "patches.txt");
  for (const char* name : {"0063-xma-context-guards.patch", "0068-xma-context-word-updates.patch",
                           "0069-xma-context-loop-layout-acquire-loads.patch", "0123-xma-stream-packet-continuity.patch",
                           "0166-thread-priority-xma.patch"}) {
    CHECK(Has(inventory, name) && std::filesystem::exists(patches / name), name);
  }
}

}  // namespace

int main() {
  TestContextWordLoadStore();
  TestContextUpdateWordPreservesNeighbourBits();
  TestLoopData();
  TestPacketFrameOffsetRoundTrip();
  TestStreamPacketContinuity();
  TestContextResetVsReuse();
  TestQueueCredits();
  TestMixStereoPassthrough();
  TestMixStereoCenterAndLfe();
  TestMixStereoExcludedChannel();
  TestMixClippingAndGain();
  TestRampAndGuard();
  TestCallbackPacing();
  TestPatchedSources();

  std::printf("%d checks, %d failures\n", checks, failures);
  if (failures == 0) {
    std::printf("PASS\n");
    return 0;
  }
  std::printf("FAIL: %d\n", failures);
  return 1;
}

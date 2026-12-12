#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "host/ui/bear/bear_capsule_layout.hpp"
#include "host/ui/bear/bear_renderer.hpp"
#include "host/ui/bear/bear_rig.hpp"
#include "host/ui/bear/bear_sfx.hpp"
#include "host/voice/host_voice_commands.hpp"

namespace {

namespace bear = micropixel::host_ui::bear;

constexpr float kFrame = 1.0F / 120.0F;
constexpr auto kPreferences = bear::DefaultBearPreferences();
constexpr bear::BearVoiceVisualState kQuiet{};
constexpr std::uint32_t kTouchId = 7U;

bool Near(float actual, float expected, float tolerance = 0.001F) { return std::abs(actual - expected) <= tolerance; }

void AdvanceAt(bear::BearRig& rig, int frames, std::uint64_t now_us) {
    for (int frame = 0; frame < frames; ++frame) rig.AdvanceSimulation(kFrame, now_us, kPreferences, kQuiet);
}

bear::BearTouchOutcome Touch(bear::BearRig& rig, bear::BearTouchPhase phase, float x, float y, std::uint64_t now_us,
                             std::uint32_t id = kTouchId) {
    return rig.HandleTouch(phase, id, x, y, now_us, kPreferences, kQuiet, false);
}

void TestPreferences() {
    static_assert(bear::ValidBearPreferences(kPreferences));
    static_assert(kPreferences.magic == 0x31544542U && kPreferences.size == 16U && kPreferences.version == 1U);
    static_assert(kPreferences.idle_timeout_seconds == 40U && kPreferences.animation_percent == 65U &&
                  kPreferences.answer_gain_per_mille == 300U && bear::AnimationScale(kPreferences) == 1.0F);
    static_assert(bear::CycleIdleTimeoutSeconds(30U) == 40U && bear::CycleIdleTimeoutSeconds(40U) == 50U &&
                  bear::CycleIdleTimeoutSeconds(50U) == 30U);
    static_assert(bear::CycleAnimationPercent(40U) == 65U && bear::CycleAnimationPercent(65U) == 100U &&
                  bear::CycleAnimationPercent(100U) == 40U);
    static_assert(bear::CycleAnswerGainPerMille(200U) == 300U && bear::CycleAnswerGainPerMille(300U) == 450U &&
                  bear::CycleAnswerGainPerMille(450U) == 200U);

    auto preferences = kPreferences;
    assert(bear::BearPreferenceEnabled(preferences, bear::kTouchSounds));
    assert(bear::BearPreferenceEnabled(preferences, bear::kContinuousListening));
    assert(!bear::BearPreferenceEnabled(preferences, bear::kStreamingResponse));
    bear::ToggleBearPreferenceFlag(&preferences, bear::kTouchSounds);
    bear::ToggleBearPreferenceFlag(&preferences, bear::kContinuousListening);
    bear::ToggleBearPreferenceFlag(&preferences, bear::kStreamingResponse);
    assert(!bear::BearPreferenceEnabled(preferences, bear::kTouchSounds));
    assert(!bear::BearPreferenceEnabled(preferences, bear::kContinuousListening));
    assert(bear::BearPreferenceEnabled(preferences, bear::kStreamingResponse));
    assert(bear::ValidBearPreferences(preferences));
    preferences.reserved = 1U;
    assert(!bear::ValidBearPreferences(preferences));
}

void TestSpringConvergence() {
    bear::BearRig rig;
    rig.Configure(420, 380, 0U);
    const auto rest = rig.Snapshot(0U);
    const float base = 380.0F * 0.245F;
    assert(Near(rest.base_radius, base));

    (void)Touch(rig, bear::BearTouchPhase::kDown, rest.center_x, rest.center_y, 0U);
    (void)Touch(rig, bear::BearTouchPhase::kMove, rest.center_x + 75.0F, rest.center_y + 40.0F, 1000U);
    // Hold the clock fixed so the target stays stationary while the springs converge.
    AdvanceAt(rig, 10, 1000U);
    const auto moving = rig.Snapshot(1000U);
    AdvanceAt(rig, 360, 1000U);
    const auto settled = rig.Snapshot(1000U);

    assert(moving.center_x > rest.center_x && moving.center_x < settled.center_x);
    // After 83ms the held pose has followed at least one fifth of the requested offset.
    assert(moving.center_x - rest.center_x > (settled.center_x - rest.center_x) * 0.2F);
    assert(moving.center_y > rest.center_y && moving.center_y < settled.center_y);
    assert(moving.tilt > rest.tilt && moving.tilt < settled.tilt);
    assert(Near(settled.center_x, rest.center_x + 75.0F * 0.075F));
    assert(Near(settled.center_y, rest.center_y + 40.0F * 0.045F));
    assert(Near(settled.tilt, 75.0F / 420.0F * 0.34F));
    const float dx = (settled.eye_x[0] + settled.eye_x[1]) * 0.5F - settled.center_x;
    const float dy = (settled.eye_y[0] + settled.eye_y[1]) * 0.5F - settled.center_y;
    assert(Near(dx * std::cos(settled.tilt) + dy * std::sin(settled.tilt), 75.0F * 0.085F));
    assert(Near(dy * std::cos(settled.tilt) - dx * std::sin(settled.tilt) + base * 0.05F, 40.0F * 0.055F));
    assert(Near(settled.body_x, base * (1.0F + 0.45F * 0.055F)));
    assert(Near(settled.body_y, base * (1.0F - 0.45F * 0.025F) * 0.965F));
    assert(Near(settled.eye_rx, base * 0.155F * (1.0F + 0.45F * 0.16F)));

    rig.CancelTouchAndHold();
    (void)rig.SetMood(bear::BearMood::kDrowsy, 1000U, kPreferences);
    AdvanceAt(rig, 5, 1000U);
    const auto closing = rig.Snapshot(1000U);
    AdvanceAt(rig, 360, 1000U);
    const auto drowsy = rig.Snapshot(1000U);
    assert(closing.eye_ry[0] < settled.eye_ry[0] && closing.eye_ry[0] > drowsy.eye_ry[0]);
    assert(Near(drowsy.eye_ry[0], base * 0.135F * 0.34F));
    assert(Near(drowsy.eye_ry[1], drowsy.eye_ry[0]));

    rig.ResetPose(0U);
    rig.AdvanceSimulation(kFrame, 40000000U, kPreferences, kQuiet);
    assert(rig.Mood() == bear::BearMood::kDrowsy);
    rig.AdvanceSimulation(kFrame, 60000000U, kPreferences, kQuiet);
    assert(rig.Mood() == bear::BearMood::kSleeping);
    assert(Touch(rig, bear::BearTouchPhase::kDown, 210.0F, 186.0F, 61000000U).cue == bear::BearSoundCue::kWake);
    assert(rig.Mood() == bear::BearMood::kWaking);
}

void TestEyeWink() {
    for (int side : {0, 1}) {
        bear::BearRig rig;
        rig.Configure(420, 380, 0U);
        const auto rest = rig.Snapshot(0U);
        assert(Touch(rig, bear::BearTouchPhase::kDown, rest.eye_x[side], rest.eye_y[side], 0U).cue ==
               bear::BearSoundCue::kNone);
        assert(Touch(rig, bear::BearTouchPhase::kUp, rest.eye_x[side], rest.eye_y[side], 0U).cue ==
               bear::BearSoundCue::kExcited);
        const auto wink = rig.Snapshot(151200U);
        assert(rig.Mood() == bear::BearMood::kExcited);
        assert(wink.eye_ry[side] < wink.eye_ry[1 - side] * 0.05F);
        const auto reopened = rig.Snapshot(360000U);
        assert(Near(reopened.eye_ry[0], reopened.eye_ry[1]));
    }
}

void TestHoldAndDrag() {
    using Phase = bear::BearTouchPhase;
    bear::BearRig rig;
    constexpr std::uint64_t kStart = 1000000U;
    rig.Configure(420, 380, kStart);
    const auto rest = rig.Snapshot(kStart);
    (void)Touch(rig, Phase::kDown, rest.center_x, rest.center_y, kStart);
    assert(rig.HoldProgress(kStart - 1U) == 0.0F);
    assert(rig.HoldProgress(kStart + 400000U) == 0.0F);
    assert(rig.HoldProgress(kStart + 500000U) == 0.0F);
    assert(Near(rig.HoldProgress(kStart + 2500000U), 2.0F / 4.5F));
    assert(!rig.ShouldEnterSettings(kStart + 4999999U));
    assert(rig.ShouldEnterSettings(kStart + 5000000U));
    assert(rig.HoldProgress(kStart + 5000000U) == 1.0F);
    assert(rig.HoldProgress(kStart + 6000000U) == 1.0F);
    rig.ClearHold();
    assert(!rig.ShouldEnterSettings(kStart + 5000000U));

    rig.ResetPose(kStart);
    (void)Touch(rig, Phase::kDown, rest.center_x, rest.center_y, kStart);
    (void)Touch(rig, Phase::kMove, rest.center_x + 40.0F, rest.center_y, kStart + 700000U, kTouchId + 1);
    (void)Touch(rig, Phase::kMove, rest.center_x + 20.0F, rest.center_y, kStart + 800000U);
    assert(rig.Mood() == bear::BearMood::kIdle);
    assert(rig.HoldProgress(kStart + 900000U) > 0.0F);
    assert(Touch(rig, Phase::kMove, rest.center_x + 21.0F, rest.center_y, kStart + 900000U).cue ==
           bear::BearSoundCue::kCurious);
    assert(rig.Mood() == bear::BearMood::kCurious);
    assert(!rig.ShouldEnterSettings(kStart + 5000000U));
    assert(rig.HoldProgress(kStart + 5000000U) == 0.0F);
    (void)Touch(rig, Phase::kUp, rest.center_x, rest.center_y, kStart + 1000000U);
    assert(rig.Mood() == bear::BearMood::kIdle);
    assert(rig.HandleTouch(Phase::kDown, kTouchId, 0.0F, 0.0F, kStart + 1000000U, kPreferences, kQuiet, true)
               .request_voice_start);
}

void TestVoiceVisualState() {
    bear::BearRig rig;
    rig.Configure(76, 76, 0U);
    for (const auto voice :
         {bear::BearVoiceVisualState{.active = true, .idle = false, .listening = true},
          bear::BearVoiceVisualState{.active = true, .idle = false, .speaking = true, .level_per_mille = 800U}}) {
        rig.AdvanceSimulation(kFrame, 8333U, kPreferences, voice);
        const auto snapshot = rig.Snapshot(8333U);
        assert(snapshot.voice_ring_alpha > 0.0F && snapshot.voice_ring_alpha <= 1.0F);
    }
    rig.AdvanceSimulation(kFrame, 16666U, kPreferences, kQuiet);
    assert(rig.Snapshot(16666U).voice_ring_alpha == 0.0F);
}

std::uint16_t MixRgb(std::uint32_t foreground, std::uint32_t background, unsigned opacity) {
    const auto channel = [&](unsigned shift) {
        const auto fg = (foreground >> shift) & 0xFFU;
        const auto bg = (background >> shift) & 0xFFU;
        return (fg * opacity + bg * (255U - opacity) + 127U) / 255U;
    };
    return static_cast<std::uint16_t>(((channel(16U) >> 3U) << 11U) | ((channel(8U) >> 2U) << 5U) |
                                      (channel(0U) >> 3U));
}

void TestRenderer(int width, int height, int stride, bool mini_capsule) {
    constexpr std::uint16_t kCanary = 0xF81FU;
    constexpr int kGuard = 64;
    static_assert(bear::kBearWarmWhiteRgb565 == 0xF7BEU && bear::kBearBlackRgb565 == 0x0841U &&
                  bear::kBearGreenRgb565 == 0x2C8BU);
    static_assert(bear::kBearWarmWhiteRgb888 == 0xF7F5F0U && bear::kBearBlackRgb888 == 0x0A0A0BU &&
                  bear::kBearGreenRgb888 == 0x2C915BU);
    std::vector<std::uint16_t> storage(kGuard + stride * height + kGuard);
    auto* pixels = storage.data() + kGuard;
    const auto is_canary = [](std::uint16_t pixel) { return pixel == kCanary; };
    std::array<bool, 65536> monochrome{};
    for (unsigned alpha = 0; alpha <= 255; ++alpha) {
        monochrome[MixRgb(bear::kBearBlackRgb888, bear::kBearWarmWhiteRgb888, alpha)] = true;
    }
    const auto ring_color =
        mini_capsule ? MixRgb(bear::kBearGreenRgb888, bear::kBearWarmWhiteRgb888, 204U) : bear::kBearGreenRgb565;

    const auto render = [&](const bear::BearRenderSnapshot& snapshot) {
        std::ranges::fill(storage, kCanary);
        bear::RenderBearPrototypeRgb565(pixels, width, height, stride, bear::kBearWarmWhiteRgb565, snapshot,
                                        mini_capsule);
        assert(std::all_of(storage.data(), pixels, is_canary));
        assert(std::all_of(pixels + stride * height, storage.data() + storage.size(), is_canary));
        std::array<int, 4> counts{};  // Warm white, black, monochrome AA, green.
        for (int y = 0; y < height; ++y) {
            const auto* row = pixels + y * stride;
            assert(std::all_of(row + width, row + stride, is_canary));
            for (int x = 0; x < width; ++x) {
                const auto pixel = row[x];
                if (pixel == bear::kBearWarmWhiteRgb565) {
                    ++counts[0];
                } else if (pixel == bear::kBearBlackRgb565) {
                    ++counts[1];
                } else if (pixel == ring_color) {
                    ++counts[3];
                } else {
                    assert(monochrome[pixel]);
                    ++counts[2];
                }
            }
        }
        return counts;
    };
    const auto pixel_at = [&](float x, float y) { return pixels[static_cast<int>(y) * stride + static_cast<int>(x)]; };

    bear::BearRig rig;
    rig.Configure(width, height, 0U);
    auto snapshot = rig.Snapshot(0U);
    snapshot.elapsed_sec = 1.25F;
    snapshot.hold_progress = mini_capsule ? 0.0F : 0.5F;
    snapshot.voice_ring_alpha = 0.8F;
    const auto counts = render(snapshot);
    for (const int count : counts) assert(count > 0);
    assert(pixel_at(snapshot.center_x, snapshot.center_y) == bear::kBearBlackRgb565);
    for (int eye = 0; eye < 2; ++eye) {
        assert(pixel_at(snapshot.eye_x[eye], snapshot.eye_y[eye]) == bear::kBearWarmWhiteRgb565);
    }
    const float ring_radius = snapshot.base_radius + (mini_capsule ? 4.0F : 15.0F);
    assert(pixel_at(snapshot.center_x + ring_radius, snapshot.center_y) == ring_color);
    assert(pixel_at(snapshot.center_x - ring_radius, snapshot.center_y) ==
           (mini_capsule ? ring_color : bear::kBearWarmWhiteRgb565));

    snapshot.hold_progress = 0.0F;
    snapshot.voice_ring_alpha = 0.0F;
    assert(render(snapshot)[3] == 0);
    const auto before_ripple = storage;
    snapshot.elapsed_sec += 1.0F;
    (void)render(snapshot);
    assert(storage != before_ripple);

    snapshot.center_x = 0.0F;
    snapshot.center_y = 0.0F;
    snapshot.eye_x[0] = 1.0F;
    snapshot.eye_y[0] = 1.0F;
    snapshot.eye_x[1] = -1.0F;
    snapshot.eye_y[1] = -1.0F;
    snapshot.tilt = 0.2F;
    snapshot.hold_progress = mini_capsule ? 0.0F : 0.5F;
    snapshot.voice_ring_alpha = 0.8F;
    const auto clipped = render(snapshot);
    assert(clipped[1] > 0 && clipped[3] > 0);
    snapshot.center_x = std::numeric_limits<float>::quiet_NaN();
    assert(render(snapshot)[0] == width * height);
}

void TestRendererInvalidDimensions() {
    std::uint16_t pixel = 0xF81FU;
    bear::RenderBearPrototypeRgb565(&pixel, 0, 1, 1, 0, {});
    bear::RenderBearPrototypeRgb565(&pixel, 1, -1, 1, 0, {});
    bear::RenderBearPrototypeRgb565(&pixel, 2, 1, 1, 0, {});
    bear::RenderBearPrototypeRgb565(nullptr, 1, 1, 1, 0, {});
    assert(pixel == 0xF81FU);
    bear::RenderBearPrototypeRgb565(&pixel, 1, 1, 1, 0x1234U, {});
    assert(pixel == 0x1234U);
}

void TestNativeRenderer() {
    constexpr int width = 236, height = 140, stride = width * 3 + 5;
    constexpr std::uint32_t ivory = 0xF7F7EFU;
    constexpr std::uint8_t canary = 0xCD;
    std::vector<std::uint8_t> partial(stride * height, canary);
    auto full = partial;
    bear::BearRig rig;
    rig.Configure(width, height, 0U);
    auto snap = rig.Snapshot(0U);
    snap.hold_progress = 1.0F;
    bear::BearRenderRect previous{};
    bear::RenderBearPrototypeRgb888(partial.data(), width, height, stride, ivory, snap, false, nullptr, &previous);
    const auto expect_bgr = [&](float x, float y, std::array<std::uint8_t, 3> bgr) {
        const auto offset = static_cast<int>(y) * stride + static_cast<int>(x) * 3;
        assert(std::equal(bgr.begin(), bgr.end(), partial.begin() + offset));
    };
    expect_bgr(0, 0, {0xEF, 0xF7, 0xF7});
    expect_bgr(snap.center_x, snap.center_y, {0x0B, 0x0A, 0x0A});
    expect_bgr(snap.eye_x[0], snap.eye_y[0], {0xEF, 0xF7, 0xF7});
    expect_bgr(snap.center_x + snap.base_radius + 15, snap.center_y, {0x5B, 0x91, 0x2C});

    // Move the tilted body and eyes across the left edge, then let the hold ring disappear.
    for (float delta : {-31.75F, -52.0F, -24.0F, 48.0F}) {
        snap.center_x += delta;
        for (float& x : snap.eye_x) x += delta;
        snap.hold_progress *= 0.4F;
        snap.tilt += 0.12F;
        snap.elapsed_sec += 0.013F;
        bear::BearRenderRect next{};
        bear::RenderBearPrototypeRgb888(full.data(), width, height, stride, ivory, snap, false, nullptr, &next);
        const bear::BearRenderRect dirty{std::min(previous.x1, next.x1), std::min(previous.y1, next.y1),
                                         std::max(previous.x2, next.x2), std::max(previous.y2, next.y2)};
        assert(dirty.x1 >= 0 && dirty.x2 < width && dirty.y1 >= 0 && dirty.y2 <= height);
        bear::RenderBearPrototypeRgb888(partial.data(), width, height, stride, ivory, snap, false, &dirty);
        assert(partial == full);
        previous = next;
    }

    // A clip through the body must leave every byte outside it (including row padding) untouched.
    const bear::BearRenderRect clip{27, 45, 63, 89};
    std::ranges::fill(partial, canary);
    bear::RenderBearPrototypeRgb888(partial.data(), width, height, stride, ivory, snap, false, &clip);
    for (int y = 0; y < height; ++y) {
        for (int byte = 0; byte < stride; ++byte) {
            const bool inside = y >= clip.y1 && y < clip.y2 && byte >= clip.x1 * 3 && byte < clip.x2 * 3;
            assert(partial[y * stride + byte] == (inside ? full[y * stride + byte] : canary));
        }
    }
}

void TestArgbCapsule() {
    constexpr int size = 96, diameter = 84, stride = size * 4 + 8;
    constexpr std::uint8_t canary = 0xCA;
    constexpr std::uint32_t ivory = 0xF7F7EFU;
    std::vector<std::uint8_t> pixels(stride * size, canary);
    bear::BearRig rig;
    rig.Configure(size, size, 0);
    const auto snap = rig.Snapshot(0);
    const auto pixel = [&](float x, float y) {
        const auto* p = pixels.data() + static_cast<int>(y) * stride + static_cast<int>(x) * 4;
        return std::array<std::uint8_t, 4>{p[0], p[1], p[2], p[3]};
    };
    const std::array<std::uint8_t, 4> black{0x0B, 0x0A, 0x0A, 255};
    const std::array<std::uint8_t, 4> warm_white{0xEF, 0xF7, 0xF7, 255};
    for (bool shadow : {false, true}) {
        bear::RenderBearCapsuleArgb8888(pixels.data(), size, stride, diameter, 0xD6D1C7U, 1.0F, shadow, ivory, snap);
        assert(pixel(0, 0)[3] == 0 && pixel(size - 1, size - 1)[3] == 0);
        assert(pixel(48, 14) == warm_white);
        assert(pixel(snap.center_x, snap.center_y) == black);
        for (int eye = 0; eye < 2; ++eye) assert(pixel(snap.eye_x[eye], snap.eye_y[eye]) == warm_white);
        bool found_partial_alpha = false;
        bool found_shadow = false;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const auto alpha = pixel(x, y)[3];
                found_partial_alpha |= alpha > 0 && alpha < 255;
                if (y > size / 2 + diameter / 2 && alpha > 0) found_shadow = true;
            }
            for (int byte = size * 4; byte < stride; ++byte) assert(pixels[y * stride + byte] == canary);
        }
        assert(found_partial_alpha && found_shadow == shadow);
    }
}

void TestCapsuleThreshold() {
    using Action = bear::BearCapsuleLayout::Action;
    bear::BearCapsuleLayout layout(720.0F, 720.0F);
    assert(layout.Position().x == 620.0F && layout.Position().y == 316.0F);
    assert(layout.EndPointer(640.0F, 350.0F) == Action::kNone);
    assert(!layout.MovePointer(100.0F, 100.0F).drag_started);

    layout.BeginPointer(640.0F, 350.0F);
    const auto below = layout.MovePointer(632.0F, 342.0F);
    assert(!below.drag_started);
    assert(below.position.x == 620.0F && below.position.y == 316.0F);
    assert(layout.EndPointer(632.0F, 342.0F) == Action::kTap);

    layout.BeginPointer(640.0F, 350.0F);
    const auto threshold = layout.MovePointer(628.0F, 350.0F);
    assert(threshold.drag_started && threshold.position.x == 608.0F);
    assert(!layout.MovePointer(630.0F, 350.0F).drag_started);
    assert(layout.EndPointer(640.0F, 350.0F) == Action::kDragged);

    layout.BeginPointer(640.0F, 350.0F);
    assert(layout.EndPointer(628.0F, 350.0F) == Action::kDragged);
}

void TestCapsuleSnapping() {
    using Action = bear::BearCapsuleLayout::Action;
    constexpr bear::CapsuleMargins margins{10.0F, 30.0F, 20.0F, 10.0F};
    const auto start = bear::BearCapsuleLayout::DefaultPosition(400.0F, 300.0F, 124.0F, 56.0F, margins);
    assert(start.x == 256.0F && start.y == 132.0F);
    bear::BearCapsuleLayout layout(400.0F, 300.0F, 124.0F, 56.0F, margins);
    layout.BeginPointer(280.0F, 140.0F);
    assert(layout.EndPointer(80.0F, 0.0F) == Action::kDragged);
    assert(layout.Position().x == 56.0F && layout.Position().y == 30.0F);
    assert(layout.SnapTarget().x == 10.0F && layout.SnapTarget().y == 30.0F);
    assert(layout.IsSnapping());
    layout.Step(0.016F);
    assert(layout.Position().x > 44.5F && layout.Position().x < 56.0F);
    assert(layout.IsSnapping());
    layout.Step(kFrame);
    assert(layout.Position().x > 10.0F && layout.Position().x < 56.0F);
    layout.Step(1.0F);
    assert(layout.Position().x == 10.0F);
    assert(!layout.IsSnapping());

    layout.BeginPointer(30.0F, 40.0F);
    assert(layout.EndPointer(210.0F, 400.0F) == Action::kDragged);
    assert(layout.Position().x == 190.0F && layout.Position().y == 234.0F);
    assert(layout.SnapTarget().x == 256.0F);
    layout.Step(kFrame);
    const auto moving = layout.Position();
    assert(moving.x > 190.0F && moving.x < 256.0F);

    layout.BeginPointer(moving.x + 10.0F, moving.y);
    layout.Step(1.0F);
    assert(layout.Position().x == moving.x);
    assert(layout.EndPointer(moving.x + 10.0F, moving.y) == Action::kTap);
    layout.Step(1.0F);
    assert(layout.Position().x == 256.0F && layout.Position().y == 234.0F);

    const auto clamped = layout.ClampPosition(-100.0F, 1000.0F, 400.0F, 300.0F);
    assert(clamped.x == 10.0F && clamped.y == 234.0F);
    const auto oversized = layout.ClampPosition(30.0F, 30.0F, 100.0F, 50.0F);
    assert(oversized.x == 0.0F && oversized.y == 0.0F);
}

void TestCapsuleFling() {
    using Action = bear::BearCapsuleLayout::Action;
    for (bool pause : {false, true}) {
        bear::BearCapsuleLayout layout(400, 300, 84, 84);
        layout.BeginPointer(310, 118, 10000);
        (void)layout.MovePointer(240, 128, 30000);
        (void)layout.MovePointer(195, 145, 50000);
        const auto release = layout.Position();
        // Still right of center, travelling diagonally toward the left.
        assert(release.x > 158.0F);
        if (pause) {
            (void)layout.MovePointer(195, 145, 120000);
        }
        assert(layout.EndPointer(195, 145, pause ? 150000 : 51000) == Action::kDragged);
        const float edge = pause ? 304.0F : 12.0F;
        assert(layout.SnapTarget().x == edge);
        layout.Step(0.001F);
        if (pause) {
            assert(layout.Position().x > release.x && layout.Position().y == release.y);
        } else {
            // A spring starting from rest could travel only ~0.06px in this first millisecond.
            assert(layout.Position().x < release.x - 0.5F && layout.Position().y > release.y + 0.1F);
        }
        layout.Step(1.5F);
        assert(!layout.IsSnapping() && layout.Position().x == edge);
        assert(layout.Position().y >= release.y && layout.Position().y <= 204.0F);
    }
}

void TestSfxAndCommands() {
    namespace host_voice = micropixel::host::voice;
    for (int id : {1, 2, 3, 4, 101, 102, 103, 104}) {
        assert(host_voice::IsValidHostLocalCommand(id));
    }
    for (int id : {-1, 0, 5, 100, 105}) {
        assert(!host_voice::IsValidHostLocalCommand(id));
    }

    bear::BearSfxPlayer player;
    std::vector<micropixel_audio_tone_t> played;
    auto record = [&](const micropixel_audio_tone_t& tone) { played.push_back(tone); };
    const auto prefs = bear::DefaultBearPreferences();

    player.Play(bear::BearSoundCue::kExcited, 1000000LL, prefs, record);
    assert(played.size() == 1U && played[0].waveform == MICROPIXEL_AUDIO_WAVE_TRIANGLE &&
           played[0].frequency_millihz == 523000U);
    assert(player.HasPending() && player.NextDueUs() == 1075000LL);
    player.Tick(1074999LL, record);
    assert(played.size() == 1U && player.HasPending());
    player.Tick(1075000LL, record);
    assert(played.size() == 2U && !player.HasPending() && played[1].waveform == MICROPIXEL_AUDIO_WAVE_SINE &&
           played[1].frequency_millihz == 784000U);

    // Rate limiting suppresses repeat kExcited inside 667 ms.
    player.Play(bear::BearSoundCue::kExcited, 1500000LL, prefs, record);
    assert(played.size() == 2U);
    player.Play(bear::BearSoundCue::kExcited, 1667000LL, prefs, record);
    assert(played.size() == 3U && player.HasPending());

    // Flag gating: disabling kTouchSounds blocks touch cues; disabling kWakeCue blocks wake/sleep.
    auto no_touch = prefs;
    bear::ToggleBearPreferenceFlag(&no_touch, bear::kTouchSounds);
    const size_t count_before = played.size();
    player.Play(bear::BearSoundCue::kListen, 3000000LL, no_touch, record);
    player.Play(bear::BearSoundCue::kCurious, 3000000LL, no_touch, record);
    assert(played.size() == count_before);

    auto no_wake = prefs;
    bear::ToggleBearPreferenceFlag(&no_wake, bear::kWakeCue);
    player.Play(bear::BearSoundCue::kWake, 4000000LL, no_wake, record);
    player.Play(bear::BearSoundCue::kSleep, 4000000LL, no_wake, record);
    assert(played.size() == count_before);
}

}  // namespace

int main() {
    TestPreferences();
    TestSpringConvergence();
    TestEyeWink();
    TestHoldAndDrag();
    TestVoiceVisualState();
    TestRenderer(420, 380, 427, false);
    TestRenderer(76, 76, 83, true);
    TestRendererInvalidDimensions();
    TestNativeRenderer();
    TestArgbCapsule();
    TestCapsuleThreshold();
    TestCapsuleSnapping();
    TestCapsuleFling();
    TestSfxAndCommands();
}

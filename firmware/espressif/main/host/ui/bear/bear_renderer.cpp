#include "host/ui/bear/bear_renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>

namespace micropixel::host_ui::bear {
namespace {

struct Point final {
    float x;
    float y;
};

struct Canvas final {
    std::uint16_t* pixels;
    std::int32_t width;
    std::int32_t height;
    std::int32_t stride;
    BearRenderRect clip;

    std::uint16_t* Row(std::int32_t y) const { return pixels + static_cast<std::ptrdiff_t>(y) * stride; }
};

struct Color final {
    std::uint32_t rgb888;
    std::uint16_t rgb565;
};

constexpr Color kWarmWhite{kBearWarmWhiteRgb888, kBearWarmWhiteRgb565};
constexpr Color kBlack{kBearBlackRgb888, kBearBlackRgb565};
constexpr Color kGreen{kBearGreenRgb888, kBearGreenRgb565};
constexpr float kRippleExtent = 0.012F;
constexpr float kBodyFringe = 1.35F;
constexpr float kEyeFringe = 1.25F;

std::uint32_t Expand(std::uint16_t pixel) {
    if (pixel == kWarmWhite.rgb565) return kWarmWhite.rgb888;
    if (pixel == kBlack.rgb565) return kBlack.rgb888;
    const std::uint32_t r = (pixel >> 11U) & 31U;
    const std::uint32_t g = (pixel >> 5U) & 63U;
    const std::uint32_t b = pixel & 31U;
    return ((r << 3U | r >> 2U) << 16U) | ((g << 2U | g >> 4U) << 8U) | (b << 3U | b >> 2U);
}

std::uint16_t Blend(std::uint16_t pixel, Color color, float alpha) {
    if (alpha <= 0.0F) return pixel;
    if (alpha >= 1.0F) return color.rgb565;
    const auto fg = static_cast<std::uint32_t>(alpha * 255.0F + 0.5F);
    const auto bg = 255U - fg;
    const auto rgb = Expand(pixel);
    const auto mix = [&](unsigned shift) {
        return ((((color.rgb888 >> shift) & 255U) * fg + ((rgb >> shift) & 255U) * bg + 127U) / 255U);
    };
    return static_cast<std::uint16_t>(((mix(16U) >> 3U) << 11U) | ((mix(8U) >> 2U) << 5U) | (mix(0U) >> 3U));
}

// Map a geometric edge to the first pixel whose center lies at or beyond it.
std::int32_t PixelIndex(float edge, std::int32_t limit) {
    const float index = std::ceil(edge - 0.5F);
    if (index >= static_cast<float>(limit)) return limit;
    if (index > 0.0F) return static_cast<std::int32_t>(index);
    return 0;
}

BearRenderRect ClipRect(const BearRenderRect* area, std::int32_t width, std::int32_t height) {
    if (!area) return {0, 0, width, height};
    return {std::clamp<std::int32_t>(area->x1, 0, width), std::clamp<std::int32_t>(area->y1, 0, height),
            std::clamp<std::int32_t>(area->x2, 0, width), std::clamp<std::int32_t>(area->y2, 0, height)};
}

struct Ripple final {
    float sin3_phase;
    float cos3_phase;
    float sin5_phase;
    float cos5_phase;

    float operator()(float cosine, float sine) const {
        const float c2 = cosine * cosine;
        const float s2 = sine * sine;
        const float cos3 = cosine * (4.0F * c2 - 3.0F);
        const float sin3 = sine * (3.0F - 4.0F * s2);
        const float cos5 = cosine * (c2 * (16.0F * c2 - 20.0F) + 5.0F);
        const float sin5 = sine * (s2 * (16.0F * s2 - 20.0F) + 5.0F);
        return 1.0F + 0.008F * (sin3 * cos3_phase + cos3 * sin3_phase) +
               0.004F * (sin5 * cos5_phase + cos5 * sin5_phase);
    }
};

template <typename RadialScale>
void DrawOval(const Canvas& canvas, Point center, float rx, float ry, float cosine, float sine, Color color,
              float fringe, float ripple_extent, RadialScale radial_scale) {
    const float min_radius = std::min(rx, ry);
    const float max_radius = static_cast<float>(std::max(canvas.width, canvas.height)) * 2.0F;
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !(rx >= 0.0001F && rx <= max_radius) ||
        !(ry >= 0.0001F && ry <= max_radius)) {
        return;
    }

    const float inv_rx = 1.0F / rx;
    const float inv_ry = 1.0F / ry;
    const float xx = (cosine * inv_rx) * (cosine * inv_rx) + (sine * inv_ry) * (sine * inv_ry);
    const float xy = cosine * sine * (inv_rx * inv_rx - inv_ry * inv_ry);
    const float row_factor = (inv_rx * inv_ry) * (inv_rx * inv_ry) / xx;
    const float inv_xx = 1.0F / xx;
    const float inner = 1.0F - ripple_extent;
    const float outer = 1.0F + ripple_extent + fringe / min_radius;

    const float rx2 = rx * rx;
    const float ry2 = ry * ry;
    const float c2 = cosine * cosine;
    const float s2 = sine * sine;
    const float extent_x = (1.0F + ripple_extent) * std::sqrt(rx2 * c2 + ry2 * s2) + fringe;
    const float extent_y = (1.0F + ripple_extent) * std::sqrt(rx2 * s2 + ry2 * c2) + fringe;
    const auto top = std::max(PixelIndex(center.y - extent_y, canvas.height), canvas.clip.y1);
    const auto bottom = std::min(PixelIndex(center.y + extent_y, canvas.height), canvas.clip.y2);
    const auto box_left = std::max(PixelIndex(center.x - extent_x, canvas.width), canvas.clip.x1);
    const auto box_right = std::min(PixelIndex(center.x + extent_x, canvas.width), canvas.clip.x2);

    for (auto y = top; y < bottom; ++y) {
        const float dy = static_cast<float>(y) + 0.5F - center.y;
        const float row_distance = row_factor * dy * dy;
        if (row_distance >= outer * outer) continue;

        // Complete the square in screen x to fill the guaranteed opaque span in one pass.
        const float row_center = center.x - xy * inv_xx * dy;
        const float outer_x = std::sqrt((outer * outer - row_distance) * inv_xx);
        const auto left = std::max(box_left, PixelIndex(row_center - outer_x, canvas.width));
        const auto right = std::min(box_right, PixelIndex(row_center + outer_x, canvas.width));
        if (left >= right) continue;

        auto solid_left = right;
        auto solid_right = right;
        if (row_distance < inner * inner) {
            const float inner_x = std::sqrt((inner * inner - row_distance) * inv_xx);
            solid_left = std::clamp(PixelIndex(row_center - inner_x, canvas.width), left, right);
            solid_right = std::clamp(PixelIndex(row_center + inner_x, canvas.width), solid_left, right);
        }
        auto* row = canvas.Row(y);
        std::fill(row + solid_left, row + solid_right, color.rgb565);

        const auto feather = [&](std::int32_t from, std::int32_t to) {
            for (auto x = from; x < to; ++x) {
                const float dx = static_cast<float>(x) + 0.5F - center.x;
                const float local_x = (cosine * dx + sine * dy) * inv_rx;
                const float local_y = (cosine * dy - sine * dx) * inv_ry;
                const float distance = std::sqrt(local_x * local_x + local_y * local_y);
                if (distance <= inner) {
                    row[x] = color.rgb565;
                    continue;
                }
                const float inverse = 1.0F / distance;
                const float edge = radial_scale(local_x * inverse, local_y * inverse);
                // The prototype extends the fringe along the screen-space ray from the center.
                const float radial_length = std::sqrt(dx * dx + dy * dy) * inverse;
                const float alpha = 1.0F + (edge - distance) * radial_length / fringe;
                row[x] = Blend(row[x], color, alpha);
            }
        };
        feather(left, solid_left);
        feather(solid_right, right);
    }
}

void PaintSpan(const Canvas& canvas, int y, int first, int end, Color color, float alpha) {
    auto* row = canvas.Row(y);
    if (alpha >= 1.0F) {
        std::fill(row + first, row + end, color.rgb565);
    } else {
        for (int x = first; x < end; ++x) row[x] = Blend(row[x], color, alpha);
    }
}

template <int Bytes>
struct NativeCanvas final {
    std::uint8_t* pixels;
    int width, height, stride;
    BearRenderRect clip;

    std::uint8_t* At(int x, int y) const {
        return pixels + static_cast<std::ptrdiff_t>(y) * stride + static_cast<std::ptrdiff_t>(x) * Bytes;
    }
};

std::uint8_t MixChannel(unsigned fg, unsigned bg, unsigned opacity) {
    return static_cast<std::uint8_t>((fg * opacity + bg * (255U - opacity) + 127U) / 255U);
}

void BlendBgr(std::uint8_t* pixel, std::uint32_t rgb, unsigned opacity) {
    for (unsigned channel = 0; channel < 3; ++channel) {
        pixel[channel] = MixChannel((rgb >> (channel * 8U)) & 255U, pixel[channel], opacity);
    }
}

template <int Bytes>
void PaintSpan(const NativeCanvas<Bytes>& canvas, int y, int first, int end, Color color, float alpha) {
    auto* pixel = canvas.At(first, y);
    if (alpha >= 1.0F) {
        const auto b = static_cast<std::uint8_t>(color.rgb888);
        const auto g = static_cast<std::uint8_t>(color.rgb888 >> 8U);
        const auto r = static_cast<std::uint8_t>(color.rgb888 >> 16U);
        for (int x = first; x < end; ++x, pixel += Bytes) {
            pixel[0] = b;
            pixel[1] = g;
            pixel[2] = r;
            if constexpr (Bytes == 4) pixel[3] = 255;
        }
    } else {
        const auto opacity = static_cast<unsigned>(alpha * 255.0F + 0.5F);
        for (int x = first; x < end; ++x, pixel += Bytes) BlendBgr(pixel, color.rgb888, opacity);
    }
}

template <typename Surface>
void FillQuad(const Surface& canvas, const std::array<Point, 4>& points, Color color, float alpha) {
    float top = points[0].y;
    float bottom = top;
    for (const auto point : points) {
        top = std::min(top, point.y);
        bottom = std::max(bottom, point.y);
    }
    const auto end_y = std::min(PixelIndex(bottom, canvas.height), canvas.clip.y2);
    for (auto y = std::max(PixelIndex(top, canvas.height), canvas.clip.y1); y < end_y; ++y) {
        const float sample_y = static_cast<float>(y) + 0.5F;
        float left = std::numeric_limits<float>::infinity();
        float right = -left;
        for (std::size_t i = 0; i < points.size(); ++i) {
            auto a = points[i];
            auto b = points[(i + 1U) % points.size()];
            if (a.y > b.y) std::swap(a, b);
            if (sample_y < a.y || sample_y >= b.y) continue;
            const float x = a.x + (b.x - a.x) * ((sample_y - a.y) / (b.y - a.y));
            left = std::min(left, x);
            right = std::max(right, x);
        }
        const auto first = std::max(PixelIndex(left, canvas.width), canvas.clip.x1);
        const auto end = std::min(PixelIndex(right, canvas.width), canvas.clip.x2);
        if (first < end) PaintSpan(canvas, y, first, end, color, alpha);
    }
}

template <typename Surface>
void DrawRing(const Surface& canvas, Point center, float inner, float outer, float progress, float alpha) {
    constexpr int kSegments = 48;
    constexpr float kSegmentAngle = 2.0F * std::numbers::pi_v<float> / kSegments;
    if (!(progress > 0.0F) || !(alpha > 0.0F) || !std::isfinite(center.x) || !std::isfinite(center.y)) return;

    const auto count = static_cast<int>(std::min(progress, 1.0F) * kSegments);
    const auto position = [center](Point direction, float radius) {
        return Point{center.x + direction.x * radius, center.y + direction.y * radius};
    };
    Point first{0.0F, -1.0F};
    for (int i = 0; i < count; ++i) {
        const float angle = static_cast<float>(i + 1) * kSegmentAngle;
        const Point second = i + 1 == kSegments ? Point{0.0F, -1.0F} : Point{std::sin(angle), -std::cos(angle)};
        FillQuad(canvas,
                 {position(first, inner), position(second, inner), position(second, outer), position(first, outer)},
                 kGreen, alpha);
        first = second;
    }
}

// The prototype has 96 body vertices and 48 eye vertices. Keep the unit circle in
// read-only storage and stream pairs of opposing edges, avoiding per-frame vertex buffers.
constexpr int kVertexCount = 96;
constexpr auto kDirections = [] {
    std::array<Point, kVertexCount> directions{};
    Point d{1, 0};
    for (int i = 0; i < 24; ++i) {
        directions[i] = d;
        directions[i + 24] = {-d.y, d.x};
        directions[i + 48] = {-d.x, -d.y};
        directions[i + 72] = {d.y, -d.x};
        constexpr float c = 0.997858923F, s = 0.065403129F;
        d = {d.x * c - d.y * s, d.y * c + d.x * s};
    }
    return directions;
}();

struct EdgePair {
    Point inner, outer;
};

// Interpolate coverage from the opaque edge to the transparent edge, using
// the same two triangles as the prototype fringe quad.
template <int Bytes>
void FeatherTriangle(const NativeCanvas<Bytes>& canvas, Point a, Point b, Point tip, bool opaque_tip, Color color) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float determinant = dx * (tip.y - a.y) - dy * (tip.x - a.x);
    if (determinant == 0.0F) return;
    const auto first_y = std::max(canvas.clip.y1, PixelIndex(std::min({a.y, b.y, tip.y}), canvas.height));
    const auto end_y = std::min(canvas.clip.y2, PixelIndex(std::max({a.y, b.y, tip.y}), canvas.height));
    const std::array<Point, 3> points{a, b, tip};
    for (int y = first_y; y < end_y; ++y) {
        const float sy = static_cast<float>(y) + 0.5F;
        float left = std::numeric_limits<float>::infinity(), right = -left;
        for (int i = 0; i < 3; ++i) {
            auto p = points[i], q = points[(i + 1) % 3];
            if (p.y > q.y) std::swap(p, q);
            if (sy < p.y || sy >= q.y) continue;
            const float x = p.x + (q.x - p.x) * ((sy - p.y) / (q.y - p.y));
            left = std::min(left, x);
            right = std::max(right, x);
        }
        const auto first = std::max(canvas.clip.x1, PixelIndex(left, canvas.width));
        const auto end = std::min(canvas.clip.x2, PixelIndex(right, canvas.width));
        for (int x = first; x < end; ++x) {
            const float weight = (dx * (sy - a.y) - dy * (static_cast<float>(x) + 0.5F - a.x)) / determinant;
            const float alpha = std::clamp(opaque_tip ? weight : 1.0F - weight, 0.0F, 1.0F);
            BlendBgr(canvas.At(x, y), color.rgb888, static_cast<unsigned>(alpha * 255.0F + 0.5F));
        }
    }
}

template <int Bytes, typename RadialScale>
void DrawPolygonOval(const NativeCanvas<Bytes>& canvas, Point center, float rx, float ry, float cosine, float sine,
                     int count, float fringe, Color color, RadialScale scale) {
    const float limit = 2.0F * std::max(canvas.width, canvas.height);
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !(rx >= 0.0001F && rx <= limit) ||
        !(ry >= 0.0001F && ry <= limit))
        return;

    const auto vertex = [&](int i) -> EdgePair {
        const Point dir = kDirections[i % kVertexCount];
        const float r = scale(dir.x, dir.y);
        const float lx = dir.x * rx * r, ly = dir.y * ry * r;
        const float dx = lx * cosine - ly * sine, dy = lx * sine + ly * cosine;
        const float outer = 1.0F + fringe / std::sqrt(dx * dx + dy * dy);
        return {{center.x + dx, center.y + dy}, {center.x + dx * outer, center.y + dy * outer}};
    };
    const auto feather = [&](EdgePair a, EdgePair b) {
        FeatherTriangle(canvas, a.inner, b.inner, b.outer, false, color);
        FeatherTriangle(canvas, b.outer, a.outer, a.inner, true, color);
    };

    constexpr int top = kVertexCount * 3 / 4;
    EdgePair left = vertex(top), right = left;
    const int step = kVertexCount / count;
    for (int i = step; i <= kVertexCount / 2; i += step) {
        const EdgePair next_left = vertex(top - i), next_right = vertex(top + i);
        FillQuad(canvas, {left.inner, right.inner, next_right.inner, next_left.inner}, color, 1.0F);
        feather(next_left, left);
        feather(right, next_right);
        left = next_left;
        right = next_right;
    }
}

bool ValidPose(const BearRenderSnapshot& s, int width, int height) {
    return s.base_radius > 0.0F && s.base_radius <= std::min(width, height) && std::isfinite(s.tilt) &&
           std::isfinite(s.elapsed_sec) && std::isfinite(s.center_x) && std::isfinite(s.center_y);
}

template <int Bytes>
void RenderNative(const NativeCanvas<Bytes>& canvas, std::uint32_t background, std::uint32_t eyes,
                  const BearRenderSnapshot& s, bool mini_capsule) {
    if (canvas.clip.x1 >= canvas.clip.x2 || canvas.clip.y1 >= canvas.clip.y2) return;
    for (int y = canvas.clip.y1; y < canvas.clip.y2; ++y)
        PaintSpan(canvas, y, canvas.clip.x1, canvas.clip.x2, {background, 0}, 1.0F);
    if (!ValidPose(s, canvas.width, canvas.height)) return;

    const Point center{s.center_x, s.center_y};
    const float cosine = std::cos(s.tilt), sine = std::sin(s.tilt);
    const float phase3 = 0.72F * s.elapsed_sec, phase5 = -0.53F * s.elapsed_sec;
    const Ripple ripple{std::sin(phase3), std::cos(phase3), std::sin(phase5), std::cos(phase5)};
    DrawPolygonOval(canvas, center, s.body_x, s.body_y, cosine, sine, 96, kBodyFringe, kBlack, ripple);
    for (int i = 0; i < 2; ++i) {
        DrawPolygonOval(canvas, {s.eye_x[i], s.eye_y[i]}, s.eye_rx, s.eye_ry[i], cosine, sine, 48, kEyeFringe,
                        {eyes, 0}, [](float, float) { return 1.0F; });
    }
    if (s.hold_progress > 0.0F) {
        DrawRing(canvas, center, s.base_radius + 12.0F, s.base_radius + 18.0F, s.hold_progress, 1.0F);
    } else if (mini_capsule && s.voice_ring_alpha > 0.0F) {
        DrawRing(canvas, center, s.base_radius + 3.0F, s.base_radius + 5.0F, 1.0F, s.voice_ring_alpha);
    }
}

bool ValidBuffer(const std::uint8_t* dst, int width, int height, int stride, unsigned bytes) {
    if (!dst || width <= 0 || height <= 0 || stride <= 0) return false;
    const auto row = static_cast<std::uint64_t>(width) * bytes;
    return row <= static_cast<unsigned>(stride) &&
           static_cast<std::uint64_t>(height - 1) * stride + row <= std::numeric_limits<std::ptrdiff_t>::max();
}

}  // namespace

BearRenderRect BearPrototypeBounds(std::int32_t width, std::int32_t height, const BearRenderSnapshot& s,
                                   bool mini_capsule) {
    if (!ValidPose(s, width, height)) return {};
    BearRenderRect result{width, height, 0, 0};
    const auto include = [&](float x, float y, float ex, float ey) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(ex) || !std::isfinite(ey)) return;
        result.x1 = std::min(result.x1, PixelIndex(x - ex - 2.0F, width));
        result.y1 = std::min(result.y1, PixelIndex(y - ey - 2.0F, height));
        result.x2 = std::max(result.x2, PixelIndex(x + ex + 2.0F, width));
        result.y2 = std::max(result.y2, PixelIndex(y + ey + 2.0F, height));
    };
    const float c = std::cos(s.tilt), t = std::sin(s.tilt);
    const auto oval = [&](float x, float y, float rx, float ry, float scale, float fringe) {
        if (!(rx > 0 && ry > 0)) return;
        include(x, y, scale * std::sqrt((rx * c) * (rx * c) + (ry * t) * (ry * t)) + fringe,
                scale * std::sqrt((rx * t) * (rx * t) + (ry * c) * (ry * c)) + fringe);
    };
    oval(s.center_x, s.center_y, s.body_x, s.body_y, 1.0F + kRippleExtent, kBodyFringe);
    for (int i = 0; i < 2; ++i) oval(s.eye_x[i], s.eye_y[i], s.eye_rx, s.eye_ry[i], 1.0F, kEyeFringe);
    if (s.hold_progress > 0.0F) {
        // The arc starts at twelve o'clock. Its extrema are at the endpoints and quarter turns.
        const int segments = static_cast<int>(std::min(s.hold_progress, 1.0F) * 48);
        if (segments > 0) {
            const auto endpoint = [&](int segment) {
                const auto d = kDirections[(72 + 2 * segment) % kVertexCount];
                for (float radius : {s.base_radius + 12.0F, s.base_radius + 18.0F})
                    include(s.center_x + d.x * radius, s.center_y + d.y * radius, 0, 0);
            };
            for (int i = 0; i < segments; i += 12) endpoint(i);
            endpoint(segments);
        }
    } else if (mini_capsule && s.voice_ring_alpha > 0.0F) {
        include(s.center_x, s.center_y, s.base_radius + 5.0F, s.base_radius + 5.0F);
    }
    return result.x1 < result.x2 && result.y1 < result.y2 ? result : BearRenderRect{};
}

void RenderBearPrototypeRgb888(std::uint8_t* dst, std::int32_t width, std::int32_t height, std::int32_t stride_bytes,
                               std::uint32_t bg_rgb888, const BearRenderSnapshot& snapshot, bool mini_capsule,
                               const BearRenderRect* clip_rect, BearRenderRect* out_bounds) {
    if (width <= 0 || height <= 0) {
        if (out_bounds) *out_bounds = {};
        return;
    }
    const auto clip = ClipRect(clip_rect, width, height);
    if (out_bounds) *out_bounds = BearPrototypeBounds(width, height, snapshot, mini_capsule);
    if (!ValidBuffer(dst, width, height, stride_bytes, 3)) return;
    RenderNative(NativeCanvas<3>{dst, width, height, stride_bytes, clip}, bg_rgb888, kBearWarmIvoryRgb888, snapshot,
                 mini_capsule);
}

void RenderBearCapsuleArgb8888(std::uint8_t* dst, std::int32_t size, std::int32_t stride_bytes,
                               std::int32_t capsule_diameter, std::uint32_t border_rgb888, float border_width,
                               bool draw_shadow, std::uint32_t warm_ivory_rgb888, const BearRenderSnapshot& snapshot) {
    if (!ValidBuffer(dst, size, size, stride_bytes, 4) || capsule_diameter <= 0 || capsule_diameter > size ||
        !std::isfinite(border_width))
        return;
    const NativeCanvas<4> canvas{dst, size, size, stride_bytes, {0, 0, size, size}};
    RenderNative(canvas, warm_ivory_rgb888, warm_ivory_rgb888, snapshot, true);

    const float center = size * 0.5F;
    const float radius = capsule_diameter * 0.5F;
    const float inner = radius - std::clamp(border_width, 0.0F, radius);
    const float solid = std::max(0.0F, inner - 0.5F);
    for (int y = 0; y < size; ++y) {
        const float dy = static_cast<float>(y) + 0.5F - center;
        for (int x = 0; x < size; ++x) {
            const float dx = static_cast<float>(x) + 0.5F - center;
            const float distance2 = dx * dx + dy * dy;
            if (distance2 < solid * solid) continue;
            const float distance = std::sqrt(distance2);
            const float circle = std::clamp(radius + 0.5F - distance, 0.0F, 1.0F);
            const float face = std::clamp(inner + 0.5F - distance, 0.0F, 1.0F);
            const float border = circle - face;
            float shadow = 0;
            if (draw_shadow && circle < 1.0F) {
                const float sy = dy - 2.0F;
                const float fade = std::clamp((radius + 4.0F - std::sqrt(dx * dx + sy * sy)) * 0.25F, 0.0F, 1.0F);
                shadow = (1.0F - circle) * 0.2F * fade * fade;
            }
            auto* pixel = canvas.At(x, y);
            const float alpha = circle + shadow;
            pixel[3] = static_cast<std::uint8_t>(255.0F * alpha + 0.5F);
            for (unsigned i = 0; i < 3; ++i) {
                const auto bc = (border_rgb888 >> (i * 8U)) & 255U;
                const auto sc = (kBearBlackRgb888 >> (i * 8U)) & 255U;
                // Store straight B,G,R for PPA per-pixel alpha blending.
                pixel[i] = pixel[3]
                               ? static_cast<std::uint8_t>((face * pixel[i] + border * bc + shadow * sc) / alpha + 0.5F)
                               : 0;
            }
        }
    }
}

void RenderBearPrototypeRgb565(std::uint16_t* dst_rgb565, std::int32_t width, std::int32_t height,
                               std::int32_t stride_pixels, std::uint16_t bg_rgb565, const BearRenderSnapshot& snapshot,
                               bool mini_capsule, const BearRenderRect* clip_rect) {
    if (dst_rgb565 == nullptr || width <= 0 || height <= 0 || stride_pixels < width) return;
    const auto pixel_count = static_cast<std::uint64_t>(height - 1) * stride_pixels + width;
    if (pixel_count > std::numeric_limits<std::ptrdiff_t>::max() / sizeof(*dst_rgb565)) return;

    const auto clip = ClipRect(clip_rect, width, height);
    if (clip.x1 >= clip.x2 || clip.y1 >= clip.y2) return;
    const Canvas canvas{dst_rgb565, width, height, stride_pixels, clip};
    for (int y = clip.y1; y < clip.y2; ++y) std::fill(canvas.Row(y) + clip.x1, canvas.Row(y) + clip.x2, bg_rgb565);

    const auto& s = snapshot;
    const Point center{s.center_x, s.center_y};
    if (!(s.base_radius > 0.0F && s.base_radius <= std::min(width, height)) || !std::isfinite(s.tilt) ||
        !std::isfinite(s.elapsed_sec) || !std::isfinite(center.x) || !std::isfinite(center.y)) {
        return;
    }

    const float cosine = std::cos(s.tilt);
    const float sine = std::sin(s.tilt);
    const float phase3 = 0.72F * s.elapsed_sec;
    const float phase5 = -0.53F * s.elapsed_sec;
    const Ripple ripple{std::sin(phase3), std::cos(phase3), std::sin(phase5), std::cos(phase5)};
    DrawOval(canvas, center, s.body_x, s.body_y, cosine, sine, kBlack, kBodyFringe, kRippleExtent, ripple);

    for (int eye = 0; eye < 2; ++eye) {
        DrawOval(canvas, {s.eye_x[eye], s.eye_y[eye]}, s.eye_rx, s.eye_ry[eye], cosine, sine, kWarmWhite, kEyeFringe,
                 0.0F, [](float, float) { return 1.0F; });
    }
    if (s.hold_progress > 0.0F) {
        DrawRing(canvas, center, s.base_radius + 12.0F, s.base_radius + 18.0F, s.hold_progress, 1.0F);
    } else if (mini_capsule && s.voice_ring_alpha > 0.0F) {
        DrawRing(canvas, center, s.base_radius + 3.0F, s.base_radius + 5.0F, 1.0F, s.voice_ring_alpha);
    }
}

void RenderBearRgb565(std::uint16_t* dst_rgb565, std::int32_t width, std::int32_t height, std::int32_t stride_pixels,
                      std::uint16_t, const BearRenderSnapshot& pose, bool mini_capsule) {
    const float viewport = static_cast<float>(detail::kLegacyViewportSize);
    const float scale = static_cast<float>(std::min(width, height)) / viewport;
    const float offset_x = (static_cast<float>(width) - viewport * scale) * 0.5F;
    const float offset_y = (static_cast<float>(height) - viewport * scale) * 0.49F;
    auto snapshot = pose;
    snapshot.center_x = pose.center_x * scale + offset_x;
    snapshot.center_y = pose.center_y * scale + offset_y;
    snapshot.base_radius *= scale;
    snapshot.body_x *= scale;
    snapshot.body_y *= scale;
    snapshot.eye_rx *= scale;
    for (int eye = 0; eye < 2; ++eye) {
        snapshot.eye_x[eye] = pose.eye_x[eye] * scale + offset_x;
        snapshot.eye_y[eye] = pose.eye_y[eye] * scale + offset_y;
        snapshot.eye_ry[eye] *= scale;
    }
    RenderBearPrototypeRgb565(dst_rgb565, width, height, stride_pixels, kBearWarmWhiteRgb565, snapshot, mini_capsule);
}

}  // namespace micropixel::host_ui::bear

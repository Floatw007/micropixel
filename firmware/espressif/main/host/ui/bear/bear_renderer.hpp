#ifndef MICROPIXEL_HOST_UI_BEAR_BEAR_RENDERER_HPP
#define MICROPIXEL_HOST_UI_BEAR_BEAR_RENDERER_HPP

#include <cstdint>

#include "host/ui/bear/bear_rig.hpp"

namespace micropixel::host_ui::bear {

inline constexpr std::uint32_t kBearWarmIvoryRgb888 = 0xF7F7EFU;
inline constexpr std::uint32_t kBearWarmWhiteRgb888 = 0xF7F5F0U;
inline constexpr std::uint32_t kBearBlackRgb888 = 0x0A0A0BU;
inline constexpr std::uint32_t kBearGreenRgb888 = 0x2C915BU;
inline constexpr std::uint16_t kBearWarmWhiteRgb565 = 0xF7BEU;
inline constexpr std::uint16_t kBearBlackRgb565 = 0x0841U;
inline constexpr std::uint16_t kBearGreenRgb565 = 0x2C8BU;

// Pixel bounds with exclusive right and bottom edges.
struct BearRenderRect final {
    std::int32_t x1{}, y1{}, x2{}, y2{};
};

[[nodiscard]] BearRenderRect BearPrototypeBounds(std::int32_t width, std::int32_t height,
                                                 const BearRenderSnapshot& snapshot, bool mini_capsule = false);

// LVGL RGB888 uses B,G,R byte order. Clip and bounds are in canvas coordinates.
void RenderBearPrototypeRgb888(std::uint8_t* dst, std::int32_t width, std::int32_t height, std::int32_t stride_bytes,
                               std::uint32_t bg_rgb888, const BearRenderSnapshot& snapshot, bool mini_capsule = false,
                               const BearRenderRect* clip_rect = nullptr, BearRenderRect* out_bounds = nullptr);

// Snapshot positions refer to the padded canvas. The centered circle has the specified diameter.
void RenderBearCapsuleArgb8888(std::uint8_t* dst, std::int32_t canvas_size, std::int32_t stride_bytes,
                               std::int32_t capsule_diameter, std::uint32_t border_rgb888, float border_width,
                               bool draw_shadow, std::uint32_t warm_ivory_rgb888, const BearRenderSnapshot& snapshot);

// The caller supplies at least (height - 1) * stride_pixels + width writable pixels.
// Row padding is preserved. Use kBearWarmWhiteRgb565 for the prototype background.
void RenderBearPrototypeRgb565(std::uint16_t* dst_rgb565, std::int32_t width, std::int32_t height,
                               std::int32_t stride_pixels, std::uint16_t bg_rgb565, const BearRenderSnapshot& snapshot,
                               bool mini_capsule = false, const BearRenderRect* clip_rect = nullptr);

// Adapts the existing Home and capsule calls to the prototype viewport and palette.
void RenderBearRgb565(std::uint16_t* dst_rgb565, std::int32_t width, std::int32_t height, std::int32_t stride_pixels,
                      std::uint16_t, const BearRenderSnapshot& pose, bool mini_capsule = false);

}  // namespace micropixel::host_ui::bear

#endif

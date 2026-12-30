// Pre-rasterized 256x256 anti-aliased alpha mask of the OpenXCloud Arched Cloud X mark.
#pragma once

#include <cstdint>

namespace xs::ui {

inline constexpr int kBrandLogoMaskSize = 256;
const std::uint8_t *brand_logo_alpha_mask() noexcept;

}  // namespace xs::ui

// Pre-rasterized 96x96 anti-aliased alpha masks compiled from Microsoft Fluent UI System Icons (MIT).
#pragma once

#include <cstdint>

#include "ui.hpp"

namespace xs::ui {

inline constexpr int kFluentIconSize = 96;
const std::uint8_t *find_fluent_icon_alpha(Icon icon) noexcept;

}  // namespace xs::ui

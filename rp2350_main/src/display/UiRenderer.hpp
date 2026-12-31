#pragma once

#include "OledFramebuffer.hpp"

namespace arranger::display {

/**
 * @brief Renders main arranger view (style, BPM, bar, 5 track meters), menus, and SysEx progress.
 */
class UiRenderer {
public:
    void render_main_screen(OledFramebuffer& fb) noexcept;
};

} // namespace arranger::display

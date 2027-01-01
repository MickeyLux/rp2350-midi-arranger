#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "BitmapFont5x7.hpp"
#include "BitmapFontLarge14.hpp"
#include "OledFramebuffer.hpp"
#include "arranger/ChordDetector.hpp"
#include "storage/StyleFormat.hpp"

namespace arranger::display {

/**
 * @brief Active OLED screen page rendered by UiRenderer.
 */
enum class UiScreen : uint8_t {
    MainLive = 0, ///< Live style arranger screen (2x chord, 2x BPM, humanizer, 5 track bars).
    SongArranger, ///< Song mode screen with next-chord preview & guitar solo loop badge.
    Menu,         ///< Scrollable setup / edit menu (5 visible rows + scrollbar).
    Progress      ///< SysEx capture/restore or SD import progress dialog.
};

/**
 * @brief Per-group mixer strip state (aligned with ENC1..ENC5: DR, BS, A1, A2, A3).
 */
struct TrackGroupView {
    uint8_t level_pct = 100u; ///< 0..127%
    bool muted = false;
    bool soloed = false;
};

/**
 * @brief One row inside the scrollable setup/edit menu.
 */
struct UiMenuItem {
    char label[14]{};
    char value[10]{};
};

/**
 * @brief Pure data snapshot passed from Core 1 UI state to UiRenderer (zero hardware coupling).
 */
struct UiViewState {
    static constexpr std::size_t kMaxMenuItems = 12u;

    UiScreen screen = UiScreen::MainLive;
    const char* mode_tag = "STY";     ///< 3-char header tag: "STY", "SNG", "SMF".
    char title[24]{"InitStyle"};      ///< Active style/song/menu/progress title.

    // Transport & timing
    uint16_t bpm = 120u;
    uint16_t bar_number = 1u;
    uint8_t beat_index = 0u;          ///< 0..3 current beat in bar.
    uint8_t beats_per_bar = 4u;       ///< 2..6 (clamped to 4 dots on live bar).
    bool playing = false;
    bool sync_start_armed = false;
    bool hold_enabled = true;
    bool humanizer_enabled = false;
    bool sd_mounted = false;
    bool guitar_solo_active = false;

    // Active / queued section and live chords
    char section_label[8]{"MAIN A"};
    bool section_queued = false;
    arranger::Chord current_chord{};
    arranger::Chord next_chord{};     ///< Used in SongArranger screen.

    // 5 front-panel track groups (Drums, Bass, Acc1, Acc2, Acc3)
    std::array<TrackGroupView, storage::kTrackGroupCount> groups{};

    // Scrollable menu state (UiScreen::Menu)
    std::array<UiMenuItem, kMaxMenuItems> menu_items{};
    std::size_t menu_count = 0u;
    std::size_t menu_selected = 0u;

    // Progress dialog state (UiScreen::Progress)
    char progress_file[20]{};
    char progress_detail[22]{};
    uint8_t progress_pct = 0u;        ///< 0..100
};

/**
 * @brief Renders main arranger view, song mode, menus, and SysEx/SD progress onto OledFramebuffer.
 */
class UiRenderer {
public:
    /**
     * @brief Dispatches rendering according to @p state.screen.
     */
    void render(OledFramebuffer& fb, const UiViewState& state) const noexcept {
        switch (state.screen) {
            case UiScreen::MainLive:
                render_main_screen(fb, state);
                break;
            case UiScreen::SongArranger:
                render_song_screen(fb, state);
                break;
            case UiScreen::Menu:
                render_menu_screen(fb, state);
                break;
            case UiScreen::Progress:
                render_progress_screen(fb, state);
                break;
        }
    }

    /**
     * @brief Renders default MainLive screen (backwards-compatible helper overload).
     */
    void render_main_screen(OledFramebuffer& fb) const noexcept {
        const UiViewState defaults{};
        render_main_screen(fb, defaults);
    }

    /**
     * @brief Renders the 128x64 Live Style screen:
     *        - Inverted header bar (Mode, Style Name, SD badge, Transport)
     *        - Large 2x Chord (left) + Large 2x BPM with small "BPM" below (right)
     *        - Section badge, Beat dots, Hold badge, and Humanizer ON/OFF checkbox "[#]HUM" / "[ ]HUM"
     *        - 5 bottom track bars aligned above ENC1..ENC5 (DR, BS, A1, A2, A3)
     */
    void render_main_screen(OledFramebuffer& fb, const UiViewState& state) const noexcept {
        fb.clear(false);

        draw_header_bar(fb, state.mode_tag, state.title, state.sd_mounted,
                        state.playing, state.sync_start_armed);

        // Middle band (y = 10..37): native 14px high-res Chord (clipped cleanly left of x=76)
        char chord_str[12]{};
        arranger::ChordDetector::format_chord_name(state.current_chord, chord_str);
        BitmapFontLarge14::draw_text(fb, 2u, 11u, chord_str, true, 8u, 76u);

        // Section badge (y = 27..35)
        if (state.section_queued) {
            fb.fill_rect(1u, 27u, 38u, 9u, true);
            BitmapFont5x7::draw_text(fb, 2u, 28u, state.section_label, false, 6u);
        } else {
            BitmapFont5x7::draw_text(fb, 2u, 28u, state.section_label, true, 6u);
        }

        // 4 Beat dots (x = 41..59, y = 29..33)
        const uint8_t dot_count =
            (state.beats_per_bar >= 1u && state.beats_per_bar <= 4u) ? state.beats_per_bar : 4u;
        for (uint8_t b = 0u; b < dot_count; ++b) {
            const uint8_t dx = static_cast<uint8_t>(41u + b * 5u);
            if (state.playing && (b == (state.beat_index % dot_count))) {
                fb.fill_rect(dx, 29u, 4u, 4u, true);
            } else {
                fb.draw_rect(dx, 29u, 4u, 4u, true);
            }
        }

        // Hold badge 'H' (x = 64..74, y = 27..35)
        if (state.hold_enabled) {
            fb.fill_rect(64u, 27u, 10u, 9u, true);
            BitmapFont5x7::draw_char(fb, 67u, 28u, 'H', false);
        } else {
            fb.draw_rect(64u, 27u, 10u, 9u, true);
            BitmapFont5x7::draw_char(fb, 67u, 28u, 'H', true);
        }

        // Right zone (x = 77..127): 2x BPM + small "BPM" + Humanizer indicator
        draw_bpm_and_humanizer_panel(fb, state.bpm, state.humanizer_enabled);

        // Horizontal divider & 5 TrackGroup bars (y = 38..63)
        fb.draw_hline(0u, 38u, 128u, true);
        draw_track_bars(fb, state.groups);
    }

    /**
     * @brief Renders the Song Arranger screen with large current chord, next chord preview,
     *        guitar solo loop badge, 2x BPM, Humanizer status, and 5 track bars.
     */
    void render_song_screen(OledFramebuffer& fb, const UiViewState& state) const noexcept {
        fb.clear(false);

        char bar_hdr[8]{};
        bar_hdr[0] = 'B';
        format_uint(state.bar_number, &bar_hdr[1], 6u);
        draw_header_bar(fb, "SNG", state.title, false, state.playing, state.sync_start_armed, bar_hdr);

        char cur_chord[12]{};
        arranger::ChordDetector::format_chord_name(state.current_chord, cur_chord);
        BitmapFontLarge14::draw_text(fb, 2u, 11u, cur_chord, true, 8u, 76u);

        // Next chord preview ("->G7") or Guitar Solo Loop badge on y = 27..35
        char next_chord[12]{};
        arranger::ChordDetector::format_chord_name(state.next_chord, next_chord);
        BitmapFont5x7::draw_text(fb, 2u, 28u, ">", true, 1u);
        BitmapFont5x7::draw_text(fb, 9u, 28u, next_chord, true, 6u);

        if (state.guitar_solo_active) {
            fb.fill_rect(47u, 27u, 28u, 9u, true);
            BitmapFont5x7::draw_text(fb, 49u, 28u, "SOLO", false, 4u);
        }

        draw_bpm_and_humanizer_panel(fb, state.bpm, state.humanizer_enabled);

        fb.draw_hline(0u, 38u, 128u, true);
        draw_track_bars(fb, state.groups);
    }

    /**
     * @brief Renders a scrollable 5-row setup/edit menu with inverted cursor and scrollbar.
     */
    void render_menu_screen(OledFramebuffer& fb, const UiViewState& state) const noexcept {
        fb.clear(false);

        // Header bar with title and "sel/total" counter
        fb.fill_rect(0u, 0u, 128u, 9u, true);
        BitmapFont5x7::draw_text(fb, 2u, 1u, state.title, false, 15u);

        if (state.menu_count > 0u) {
            char counter[8]{};
            const std::size_t sel =
                (state.menu_selected < state.menu_count) ? state.menu_selected : (state.menu_count - 1u);
            std::size_t pos = format_uint(static_cast<uint32_t>(sel + 1u), counter, 3u);
            counter[pos++] = '/';
            (void)format_uint(static_cast<uint32_t>(state.menu_count), &counter[pos], 3u);
            const uint8_t cw = BitmapFont5x7::measure_width_1x(counter, 7u);
            const uint8_t cx = (cw < 126u) ? static_cast<uint8_t>(126u - cw) : 96u;
            BitmapFont5x7::draw_text(fb, cx, 1u, counter, false, 7u);

            constexpr std::size_t kVisibleRows = 5u;
            std::size_t top = 0u;
            if (sel >= kVisibleRows) {
                top = sel - (kVisibleRows - 1u);
            }
            if (state.menu_count > kVisibleRows && (top + kVisibleRows) > state.menu_count) {
                top = state.menu_count - kVisibleRows;
            }

            for (std::size_t row = 0u; row < kVisibleRows && (top + row) < state.menu_count; ++row) {
                const std::size_t idx = top + row;
                const uint8_t y = static_cast<uint8_t>(11u + row * 10u);
                const bool selected = (idx == sel);

                if (selected) {
                    fb.fill_rect(0u, static_cast<uint8_t>(y - 1u), 123u, 9u, true);
                }
                const bool fg = !selected;
                BitmapFont5x7::draw_text(fb, 2u, y, state.menu_items[idx].label, fg, 13u);

                const uint8_t vw = BitmapFont5x7::measure_width_1x(state.menu_items[idx].value, 9u);
                if (vw > 0u && vw < 121u) {
                    BitmapFont5x7::draw_text(
                        fb, static_cast<uint8_t>(121u - vw), y, state.menu_items[idx].value, fg, 9u);
                }
            }

            // Right scrollbar track (x = 125..127, y = 11..60, height = 50 px)
            fb.draw_vline(126u, 11u, 50u, true);
            if (state.menu_count > kVisibleRows) {
                const uint32_t thumb_h_raw = (50u * kVisibleRows) / static_cast<uint32_t>(state.menu_count);
                const uint8_t thumb_h = (thumb_h_raw < 8u) ? 8u : static_cast<uint8_t>(thumb_h_raw);
                const uint32_t max_top = static_cast<uint32_t>(state.menu_count - kVisibleRows);
                const uint32_t travel = static_cast<uint32_t>(50u - thumb_h);
                const uint8_t thumb_y = static_cast<uint8_t>(11u + ((top * travel) / max_top));
                fb.fill_rect(125u, thumb_y, 3u, thumb_h, true);
            } else {
                fb.fill_rect(125u, 11u, 3u, 50u, true);
            }
        }
    }

    /**
     * @brief Renders the SysEx / Micro-SD transfer progress dialog.
     */
    void render_progress_screen(OledFramebuffer& fb, const UiViewState& state) const noexcept {
        fb.clear(false);

        fb.fill_rect(0u, 0u, 128u, 9u, true);
        BitmapFont5x7::draw_text(fb, 2u, 1u, state.title, false, 20u);

        BitmapFont5x7::draw_text(fb, 4u, 14u, state.progress_file, true, 19u);
        BitmapFont5x7::draw_text(fb, 4u, 25u, state.progress_detail, true, 20u);

        // Progress bar (x = 8..119, y = 38..49)
        const uint8_t pct = (state.progress_pct <= 100u) ? state.progress_pct : 100u;
        fb.draw_rect(8u, 38u, 112u, 12u, true);
        const uint8_t fill_w = static_cast<uint8_t>((static_cast<uint32_t>(pct) * 108u) / 100u);
        if (fill_w > 0u) {
            fb.fill_rect(10u, 40u, fill_w, 8u, true);
        }

        char pct_str[6]{};
        const std::size_t n = format_uint(pct, pct_str, 4u);
        pct_str[n] = '%';
        pct_str[n + 1u] = '\0';
        const uint8_t pw = BitmapFont5x7::measure_width_1x(pct_str, 5u);
        const uint8_t px = (pw < 128u) ? static_cast<uint8_t>((128u - pw) / 2u) : 0u;
        BitmapFont5x7::draw_text(fb, px, 54u, pct_str, true, 5u);
    }

private:
    static std::size_t format_uint(uint32_t value, char* out, std::size_t max_digits) noexcept {
        if (max_digits == 0u) {
            return 0u;
        }
        char tmp[10]{};
        std::size_t n = 0u;
        do {
            tmp[n++] = static_cast<char>('0' + (value % 10u));
            value /= 10u;
        } while (value > 0u && n < sizeof(tmp));

        const std::size_t len = (n < max_digits) ? n : max_digits;
        for (std::size_t i = 0u; i < len; ++i) {
            out[i] = tmp[n - 1u - i];
        }
        out[len] = '\0';
        return len;
    }

    static void draw_header_bar(
        OledFramebuffer& fb,
        const char* mode_tag,
        const char* title,
        bool sd_mounted,
        bool playing,
        bool sync_armed,
        const char* extra_right = nullptr) noexcept {
        fb.fill_rect(0u, 0u, 128u, 9u, true);
        BitmapFont5x7::draw_text(fb, 2u, 1u, (mode_tag != nullptr) ? mode_tag : "STY", false, 3u);
        fb.draw_vline(21u, 0u, 9u, false);
        BitmapFont5x7::draw_text(fb, 24u, 1u, title, false, 11u);

        if (extra_right != nullptr) {
            BitmapFont5x7::draw_text(fb, 84u, 1u, extra_right, false, 4u);
        } else if (sd_mounted) {
            BitmapFont5x7::draw_text(fb, 93u, 1u, "SD", false, 2u);
        }

        const char* transport = playing ? "PLY" : (sync_armed ? "SNC" : "STP");
        BitmapFont5x7::draw_text(fb, 108u, 1u, transport, false, 3u);
    }

    static void draw_bpm_and_humanizer_panel(
        OledFramebuffer& fb,
        uint16_t bpm,
        bool humanizer_enabled) noexcept {
        // Vertical separator between chord zone and BPM/Humanizer panel
        fb.draw_vline(77u, 10u, 28u, true);

        // Native 14px tabular BPM value centered in right zone (x = 79..127, y = 11..24)
        char bpm_str[6]{};
        (void)format_uint(bpm, bpm_str, 3u);
        const uint8_t bw = BitmapFontLarge14::measure_width(bpm_str, 3u);
        const uint8_t bx = (bw < 48u) ? static_cast<uint8_t>(79u + ((48u - bw) / 2u)) : 79u;
        BitmapFontLarge14::draw_text(fb, bx, 11u, bpm_str, true, 3u);

        // Small "BPM" label directly underneath (x = 80..97, y = 28)
        BitmapFont5x7::draw_text(fb, 80u, 28u, "BPM", true, 3u);

        // Humanizer ON/OFF indicator (x = 101..125, y = 28):
        // Filled 5x5 square "[#]HUM" when ON, hollow 5x5 square "[ ]HUM" when OFF.
        if (humanizer_enabled) {
            fb.fill_rect(101u, 29u, 5u, 5u, true);
        } else {
            fb.draw_rect(101u, 29u, 5u, 5u, true);
        }
        BitmapFont5x7::draw_text(fb, 108u, 28u, "HUM", true, 3u);
    }

    static void draw_track_bars(
        OledFramebuffer& fb,
        const std::array<TrackGroupView, storage::kTrackGroupCount>& groups) noexcept {
        static constexpr const char* kGroupLabels[storage::kTrackGroupCount] = {
            "DR", "BS", "A1", "A2", "A3"
        };

        bool any_solo = false;
        for (const auto& g : groups) {
            if (g.soloed) {
                any_solo = true;
                break;
            }
        }

        for (std::size_t i = 0u; i < storage::kTrackGroupCount; ++i) {
            const uint8_t col_x = static_cast<uint8_t>(2u + i * 25u);
            const uint8_t bar_x = static_cast<uint8_t>(col_x + 4u);
            const auto& g = groups[i];
            const bool audible = any_solo ? g.soloed : !g.muted;

            // Level bar frame (16 x 13 px @ y = 40..52)
            fb.draw_rect(bar_x, 40u, 16u, 13u, true);
            if (!audible) {
                // Draw 'X' inside muted/non-soloed bar for instant visual clarity
                for (uint8_t d = 2u; d < 11u; ++d) {
                    fb.set_pixel(static_cast<uint8_t>(bar_x + d + 1u), static_cast<uint8_t>(40u + d), true);
                    fb.set_pixel(static_cast<uint8_t>(bar_x + 14u - d), static_cast<uint8_t>(40u + d), true);
                }
            } else {
                const uint8_t clamped = (g.level_pct <= 127u) ? g.level_pct : 127u;
                const uint8_t fill_h = static_cast<uint8_t>((static_cast<uint32_t>(clamped) * 9u) / 127u);
                if (fill_h > 0u) {
                    fb.fill_rect(
                        static_cast<uint8_t>(bar_x + 2u),
                        static_cast<uint8_t>(51u - fill_h),
                        12u,
                        fill_h,
                        true);
                }
            }

            // Group label (y = 55..63)
            if (g.soloed) {
                fb.fill_rect(static_cast<uint8_t>(col_x + 2u), 54u, 20u, 9u, true);
                BitmapFont5x7::draw_text(fb, static_cast<uint8_t>(col_x + 6u), 55u, kGroupLabels[i], false, 2u);
            } else if (g.muted) {
                char mlabel[4]{'M', kGroupLabels[i][0], kGroupLabels[i][1], '\0'};
                BitmapFont5x7::draw_text(fb, static_cast<uint8_t>(col_x + 3u), 55u, mlabel, true, 3u);
            } else {
                BitmapFont5x7::draw_text(fb, static_cast<uint8_t>(col_x + 6u), 55u, kGroupLabels[i], true, 2u);
            }
        }
    }
};

} // namespace arranger::display

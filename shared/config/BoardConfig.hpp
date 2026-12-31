#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace arranger::config {

/**
 * @brief Hardware pinout and peripheral configuration for the single-PCB
 *        dual-MCU MIDI Arranger (max 220 x 140 mm, 100% THT).
 *
 * All GPIO numbers follow the official Raspberry Pi Pico / Pico 2 GPx numbering.
 * Both MCUs share GND and the series-protected UART link only (no 3.3V bridge).
 */
struct BoardConfig {
    // -------------------------------------------------------------------------
    // Inter-MCU UART Link (RP2350 UART1 <-> RP2040 UART0, 470R-1kR in series)
    // -------------------------------------------------------------------------
    static constexpr uint32_t kUiLinkBaudRate = 230'400;

    // -------------------------------------------------------------------------
    // RP2350 Mainboard Pinout (Pico 2)
    // -------------------------------------------------------------------------
    struct Mainboard {
        // UART0: MIDI IN / OUT (31250 baud, 8N1)
        // MIDI OUT uses 3.3V CA-033 resistors (10R / 33R) via 74HC125N buffer.
        // MIDI IN uses H11L1M / 6N138 optocoupler with galvanic isolation.
        static constexpr uint8_t kMidiUartIndex = 0;
        static constexpr uint32_t kMidiBaudRate = 31'250;
        static constexpr uint8_t kMidiTxPin = 0; ///< GP0 (UART0_TX)
        static constexpr uint8_t kMidiRxPin = 1; ///< GP1 (UART0_RX)

        // UART1: Inter-MCU link to RP2040 UI controller
        static constexpr uint8_t kUiLinkUartIndex = 1;
        static constexpr uint8_t kUiLinkTxPin = 8; ///< GP8 -> RP2040 GP1
        static constexpr uint8_t kUiLinkRxPin = 9; ///< GP9 <- RP2040 GP0

        // SPI0: SSD1309 2.42" 128x64 OLED (TX-only, GP16 MISO unused)
        static constexpr uint8_t kOledSpiIndex = 0;
        static constexpr uint32_t kOledSpiBaudHz = 8'000'000;
        static constexpr uint8_t kOledCsPin = 17;   ///< GP17 (SPI0_CSn)
        static constexpr uint8_t kOledSckPin = 18;  ///< GP18 (SPI0_SCK)
        static constexpr uint8_t kOledMosiPin = 19; ///< GP19 (SPI0_TX)
        static constexpr uint8_t kOledDcPin = 20;   ///< GP20 (Data/Command)
        static constexpr uint8_t kOledResPin = 21;  ///< GP21 (Hardware Reset)

        // SPI1: Micro-SD Card Slot (import/export only, software-controlled CS)
        // MISO and CS require external 10k pull-ups to 3V3_PERIPH.
        static constexpr uint8_t kSdSpiIndex = 1;
        static constexpr uint32_t kSdInitBaudHz = 400'000;
        static constexpr uint32_t kSdRunBaudHz = 12'000'000;
        static constexpr uint8_t kSdMisoPin = 12; ///< GP12 (SPI1_RX)
        static constexpr uint8_t kSdCsPin = 13;   ///< GP13 (Manual GPIO CS)
        static constexpr uint8_t kSdSckPin = 14;  ///< GP14 (SPI1_SCK)
        static constexpr uint8_t kSdMosiPin = 15; ///< GP15 (SPI1_TX)
        static constexpr uint8_t kSdCdPin = 26;   ///< GP26 (Card Detect, active LOW)
    };

    // -------------------------------------------------------------------------
    // RP2040 UI Controller Pinout (Pico, 23 of 26 GPIOs used, GP26-GP28 spare)
    // -------------------------------------------------------------------------
    struct UiBoard {
        // UART0: Inter-MCU link to RP2350 Mainboard
        static constexpr uint8_t kUiLinkUartIndex = 0;
        static constexpr uint8_t kUiLinkTxPin = 0; ///< GP0 -> RP2350 GP9
        static constexpr uint8_t kUiLinkRxPin = 1; ///< GP1 <- RP2350 GP8

        // SPI0: Shared shift-register bus (1x 74HC595N LEDs + 2x 74HC165N Buttons)
        static constexpr uint8_t kShiftSpiIndex = 0;
        static constexpr uint32_t kShiftSpiBaudHz = 4'000'000;
        static constexpr uint8_t kShiftSckPin = 2;   ///< GP2 (74HC595 SH_CP & 74HC165 CLK)
        static constexpr uint8_t kLedDataPin = 3;    ///< GP3 (74HC595 DS / SPI0_TX)
        static constexpr uint8_t kBtnDataPin = 4;    ///< GP4 (74HC165 #2 QH / SPI0_RX)
        static constexpr uint8_t kLedLatchPin = 5;   ///< GP5 (74HC595 ST_CP, rising edge)
        static constexpr uint8_t kBtnLoadPin = 6;    ///< GP6 (74HC165 /PL, active LOW)

        static constexpr std::size_t kLedCount = 8;
        static constexpr std::size_t kPanelButtonCount = 16;

        // Direct Footswitch Inputs (active LOW, GND-referenced, RC-debounced)
        static constexpr std::size_t kFootswitchCount = 4;
        static constexpr std::array<uint8_t, kFootswitchCount> kFootswitchPins = {
            7,  ///< GP7: FS1
            8,  ///< GP8: FS2
            9,  ///< GP9: FS3
            10  ///< GP10: FS4
        };

        // 6x Bourns PEC11R Quadrature Encoders (A/B channels directly on GPIO)
        struct EncoderPins {
            uint8_t pin_a;
            uint8_t pin_b;
        };

        static constexpr std::size_t kEncoderCount = 6;
        static constexpr std::array<EncoderPins, kEncoderCount> kEncoderPins = {{
            {11, 12}, ///< Enc 0: DATA / TEMPO / STYLE
            {13, 14}, ///< Enc 1: DRUMS
            {15, 16}, ///< Enc 2: BASS
            {17, 18}, ///< Enc 3: ACC 1
            {19, 20}, ///< Enc 4: ACC 2
            {21, 22}  ///< Enc 5: ACC 3
        }};

        // Spare ADC-capable pins (unassigned for future expression pedal / telemetry)
        static constexpr std::array<uint8_t, 3> kSpareAdcPins = {26, 27, 28};

        // Scanning & debouncing defaults
        static constexpr uint32_t kScanIntervalUs = 1'000;   ///< 1 kHz UI poll rate
        static constexpr uint8_t kDebounceTicks = 10;        ///< 10 ms software debounce
        static constexpr uint16_t kHoldThresholdMs = 600;    ///< Long-press (e.g. Solo)
        static constexpr uint16_t kChordWindowMs = 60;       ///< Paired footswitch window
    };
};

/**
 * @brief Bit indices for the 8 diffused 3mm performance LEDs on the 74HC595N.
 */
enum class PanelLed : uint8_t {
    SyncStart = 0,
    StartStop = 1,
    IntroEnd = 2,
    MainAB = 3,
    Fill1 = 4,
    Fill2 = 5,
    Hold = 6,
    ShiftMenu = 7
};

/**
 * @brief Bit indices for the 16 panel buttons shifted in via 2x 74HC165N.
 */
enum class PanelButton : uint8_t {
    // 74HC165N #1: Performance row
    SyncStart = 0,
    StartStop = 1,
    IntroEnd = 2,
    MainAB = 3,
    Fill1 = 4,
    Fill2 = 5,
    Hold = 6,
    ShiftMenu = 7,

    // 74HC165N #2: Menu & encoder push switches
    Back = 8,
    EditMenu = 9,
    EncDataPush = 10,  ///< DATA / TEMPO / STYLE (ENTER)
    EncDrumsPush = 11, ///< DRUMS (MUTE / SOLO HOLD)
    EncBassPush = 12,  ///< BASS (MUTE / SOLO HOLD)
    EncAcc1Push = 13,  ///< ACC 1 (MUTE / SOLO HOLD)
    EncAcc2Push = 14,  ///< ACC 2 (MUTE / SOLO HOLD)
    EncAcc3Push = 15   ///< ACC 3 (MUTE / SOLO HOLD)
};

/**
 * @brief Logical indices for the 6 rotary encoders.
 */
enum class PanelEncoder : uint8_t {
    DataTempoStyle = 0,
    Drums = 1,
    Bass = 2,
    Acc1 = 3,
    Acc2 = 4,
    Acc3 = 5
};

} // namespace arranger::config

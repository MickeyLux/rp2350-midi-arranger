# RP2350 MIDI Arranger

A self-contained, dual-MCU hardware MIDI Arranger designed as a compact pedalboard-ready accompaniment unit (e.g., for Kurzweil K2500 / PC3K8 or other multitimbral sound modules).

## Hardware Architecture (Single PCB, max 220 x 140 mm, 100% THT)

* **Mainboard MCU:** Raspberry Pi Pico 2 (**RP2350**, 520 KB SRAM, 4 MB Flash)
  * **Core 0:** Jitter-free, zero-allocation real-time MIDI playback engine (`480 PPQN` internal grid, exact `24 PPQN` MIDI Clock, lookahead humanizer, RTR-capable voice tracker).
  * **Core 1:** Arranger logic, SSD1309 2.42" SPI OLED rendering, Micro-SD import/export, and UART1 UI link.
* **UI Controller MCU:** Raspberry Pi Pico (**RP2040**)
  * 6x Bourns PEC11R quadrature encoders (`A`/`B` directly on GPIOs)
  * 16 panel buttons (8 performance + 2 menu + 6 encoder push) via `2x 74HC165N` on `SPI0`
  * 8 diffused 3 mm status LEDs via `1x 74HC595N` on `SPI0`
  * 4 GND-referenced footswitch inputs (`FS1`–`FS4`) with hardware RC debouncing
  * 3 spare ADC pins (`GP26`–`GP28`)
* **Power Supply:** 9 V DC pedalboard input (Boss center-negative, isolated jack) -> `R-78E5.0-1.0` buck converter (`5V_MAIN`) -> Schottky-isolated `VSYS` for both Picos + dedicated `LD1117V33` (`3V3_PERIPH`) for OLED, Micro-SD, and MIDI OUT.

## Building with the Raspberry Pi Pico VS Code Extension

`rp2350_main/` and `rp2040_ui/` are structured as **two independent Pico VS Code Extension projects** sharing `shared/` (pinout and binary UART protocol):

1. Open the Raspberry Pi Pico Extension sidebar in VS Code and click **Import Project**:
   * Import `rp2350_main/` with board **`pico2`** (RP2350).
   * Import `rp2040_ui/` with board **`pico`** (RP2040).
   *(The extension will automatically sync your locally installed Pico SDK version and generate `pico_sdk_import.cmake` + `.vscode/`.)*
2. Optionally open `rp2350-midi-arranger.code-workspace` in VS Code to view both firmware projects, `shared/`, `tests/`, `docs/`, and `hardware/` side by side.

## Running Host Unit Tests (No Pico SDK Required)

```bash
cmake -S tests -B build/tests
cmake --build build/tests
ctest --test-dir build/tests --output-on-failure
```

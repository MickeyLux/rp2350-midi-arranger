# RP2350 + RP2040 Dual-MCU MIDI Arranger — Project Context

## Communication & Language Rules
- Respond to the user in **German**.
- Write all C++ code, identifiers, comments, and commit messages in **English**.

---

## 1. Project Overview
Custom standalone hardware **MIDI Arranger & Controller** (inspired by StyleDrive) built around two Raspberry Pi Pico modules on a **single 100% THT PCB (max 220 × 140 mm)** for manual soldering and multi-decade serviceability (no mandatory companion app).

- **RP2350 Mainboard (Raspberry Pi Pico 2, ARM Cortex-M33):** Real-time MIDI playback, humanization, Yamaha `.sty` (SFF/CASM) import, Song/Arranger engine with guitar solo triggers, `.syx` bulk dump capture/playback, Micro-SD storage, and 2.42" SSD1309 OLED rendering.
- **RP2040 UI Controller (Raspberry Pi Pico):** Deterministic 1 kHz UI scan loop, 2× `74HC165N` button reading, 1× `74HC595N` LED driving, 6× `Bourns PEC11R` quadrature decoding, and 4× direct footswitch (`FS1`–`FS4`) chord/hold detection.

---

## 2. Hardware Rules & Verified Pinout (`shared/config/BoardConfig.hpp`)

### Strict Electrical Constraints
- **100% Through-Hole (THT)** components only (except pre-mounted Pico / Pico 2 modules seated in 20-pin female headers).
- **Power Supply:** 9 V DC center-negative pedalboard input → `RXEF050` PTC → `1N5822` reverse protection → `P6KE12A` TVS → `R-78E5.0-1.0` 5 V buck → two separate `1N5819` Schottky diodes feeding `VSYS_2350` and `VSYS_2040` (isolates USB VBUS when flashing). External `LD1117V33` (TO-220: Pin 1=`GND`, Pin 2=`VOUT`, Pin 3=`VIN`) supplies `+3V3_PERIPH`.
- **NEVER bridge 3.3 V between MCUs:** Three isolated 3.3 V domains exist (`+3V3_PICO`, `+3V3_UI`, `+3V3_PERIPH`). Both MCUs share **only `GND`** and the **series-protected UART link** (`470 Ω – 1 kΩ` in series on TX/RX).

### RP2350 Mainboard (Pico 2)
- **MIDI (`UART0`, 31 250 baud):** `GP0` (`MIDI_TX` → `74HC125N` buffer → `33 Ω` to DIN OUT Pin 5; `+3V3_PERIPH` → `10 Ω` to DIN OUT Pin 4), `GP1` (`MIDI_RX` ← `H11L1M` optocoupler).
- **Inter-MCU Link (`UART1`, 230 400 baud):** `GP8` (`TX` → RP2040 `GP1`), `GP9` (`RX` ← RP2040 `GP0`).
- **OLED 2.42" SSD1309 (`SPI0`, 8 MHz, TX-only):** `GP17` (`CS`), `GP18` (`SCK`), `GP19` (`MOSI`), `GP20` (`DC`), `GP21` (`RES`).
- **Micro-SD (`SPI1`, 400 kHz init / 12 MHz run):** `GP12` (`MISO` + 10 kΩ pull-up), `GP13` (`CS` + 10 kΩ pull-up), `GP14` (`SCK`), `GP15` (`MOSI`), `GP26` (`CD`, active LOW).

### RP2040 UI Controller (Pico)
- **Inter-MCU Link (`UART0`, 230 400 baud):** `GP0` (`TX` → RP2350 `GP9`), `GP1` (`RX` ← RP2350 `GP8`).
- **Shift-Register Bus (`SPI0`, 4 MHz, Mode 0, MSB first):**
  - `GP2` (`SCK` → `74HC595N` Pin 11 & both `74HC165N` Pin 2)
  - `GP3` (`MOSI` → `74HC595N` Pin 14 `DS`)
  - `GP4` (`MISO` ← `74HC165N` #2 Pin 9 `QH`; #1 `QH` feeds #2 `SER`)
  - `GP5` (`LED_LATCH` → `74HC595N` Pin 12 `ST_CP`, rising edge)
  - `GP6` (`BTN_LOAD` → both `74HC165N` Pin 1 `/PL`, active LOW)
  - **SPI Transfer Detail:** Clock 2 bytes (16 bits). `tx[0]` is flushed out of the single `74HC595N`, so `tx[1]` must hold `led_mask`. `rx[0]` arrives from `U_SR2` (bits 8–15: `Back`, `EditMenu`, `Enc0..5 Push`), `rx[1]` from `U_SR1` (bits 0–7: `SyncStart`..`ShiftMenu`). All buttons are active-LOW with 10 kΩ SIL-9 pull-ups to `+3V3_UI`.
- **Footswitches (`FS1`–`FS4`):** `GP7`–`GP10` (active-LOW, GND-referenced, RC-debounced, 60 ms paired chord window, 600 ms long-hold).
- **6× `Bourns PEC11R` Encoders:** `GP11/12` (`ENC0` Data/Tempo/Style), `GP13/14` (`ENC1` Drums), `GP15/16` (`ENC2` Bass), `GP17/18` (`ENC3` Acc1), `GP19/20` (`ENC4` Acc2), `GP21/22` (`ENC5` Acc3).
- **Spare ADC Pins:** `GP26`–`GP28` (unassigned reserve, e.g., future expression pedal).

### KiCad PCB & Front Panel ("Option B")
- **PCB size:** `220.0 × 140.0 mm` (origin top-left, `+X` right, `+Y` down); centered behind `220 × 150 mm` front panel (`+5 mm` Y offset for front-panel drill drawing).
- **6× M3 Mounting Holes:** `(7, 7)`, `(110, 7)`, `(213, 7)`, `(7, 133)`, `(110, 133)`, `(213, 133)`.
- **Top Row:** OLED active center `(54, 32)`, `ENC0` `(128, 32)`, `SW9 BACK` `(164, 34)`, `SW10 EDIT/MENU` `(190, 34)`.
- **Middle Row (5× Track Encoders, 38 mm pitch):** `Y = 74`, `X = 34, 72, 110, 148, 186`.
- **Bottom Row (8× 3 mm LEDs at `Y = 104`, 8× 12×12 mm Buttons at `Y = 118`, 25 mm pitch):** `X = 22.5, 47.5, 72.5, 97.5, 122.5, 147.5, 172.5, 197.5`.

---

## 3. Repository Structure & Build System
- `rp2350_main/` — Independent Pico SDK CMake project (`PICO_BOARD=pico2`, ARM Cortex-M33).
- `rp2040_ui/` — Independent Pico SDK CMake project (`PICO_BOARD=pico`).
- `shared/` — Common headers (`config/BoardConfig.hpp`, `protocol/UiProtocol.hpp`, etc.).
- `tests/` — Host-side C++17 unit tests (no Pico SDK dependency).
- `docs/` — Hardware BOM (`hardware_bom_tht.md`) and design notes.
- `hardware/kicad/` — Target directory for KiCad schematic & PCB files.

### Local Environment (macOS)
- Local Pico SDK: `~/.pico-sdk/sdk/2.3.1`
- Local ARM Toolchain: `~/.pico-sdk/toolchain/14_2_Rel1`
- Firmware `.uf2` binaries build cleanly via CMake / Pico extension into `build/`.
- Run host unit tests via:
  ```bash
  cmake -S tests -B build/tests
  cmake --build build/tests
  ctest --test-dir build/tests --output-on-failure
  ```

---

## 4. C++17 Firmware Coding Standards
- **Language & Flags:** C++17 with `-fno-exceptions -fno-rtti` and strict warnings (`-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion`).
- **Zero Dynamic Allocation:** No `new`, `malloc`, `std::vector`, or `std::string` in real-time MIDI, UART, or UI scan paths. Use fixed-size `std::array` and lock-free ring buffers.
- **Host Testability:** Guard all Pico SDK headers and hardware calls with `#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE` so drivers and logic can be unit-tested deterministically on the host.
- **Protocol (`shared/protocol/UiProtocol.hpp`):** Binary framing `0xAA 0x55`, `UiMsgType`, payload up to 16 bytes, CRC-8 (polynomial `0x07`).

---

## 5. Current Status & Next Milestones
- [x] Finalized dual-MCU architecture, verified 100% THT netlist, BOM, KiCad footprints, and Option-B coordinates.
- [x] Both `rp2350_main` and `rp2040_ui` compile to `.uf2` binaries; host test harness (`tests/test_main.cpp`) passing (`TempoAccumulator`, `DeliveryHeap`, `LockFreeRingBuffer`, `NoteTransposer`, `Crc32`, `SmfWriter`).
- [x] **Next 1 (RP2040):** Integrate header-only UI drivers (`ShiftRegisterBus.hpp`, `EncoderBank.hpp`, `FootswitchHandler.hpp`) and add their unit tests to `tests/test_main.cpp`.
- [x] **Next 2 (Inter-MCU Link):** Implement `UiLinkClient` (RP2040) and `UiLinkHost` (RP2350), panel button debouncing (press/release/600 ms hold + shift modifier), and the 1 kHz main loop in `rp2040_ui/src/main.cpp`.
- [x] **Next 3 (RP2350 Core):** Implemented `SSD1309` SPI0 display driver (`DisplayBusSpi.hpp`, `OledFramebuffer.hpp`, `Ssd1309Driver.hpp`), `YamahaStyParser` (SFF1/SFF2/CASM + Option-A 5-encoder `TrackGroup` mapping over all 8 internal tracks) + `SmfParser.hpp`, SPI1 Micro-SD + zero-allocation `Fat32Volume.hpp` (`SdCardSpi.hpp`, `SdStyleImporter.hpp`), and Core 0 real-time MIDI scheduler (`UartMidiOut.hpp`, `UartMidiIn.hpp`, `Humanizer.hpp`, `MidiSequencerEngine.hpp`) wired into `rp2350_main/src/main.cpp`.
- [ ] **Next 4 (Hardware):** Draw schematic and 2-layer THT PCB in KiCad (`hardware/kicad/`).

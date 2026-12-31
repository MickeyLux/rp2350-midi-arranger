# Hardware BOM (100% THT, Single PCB max 220 x 140 mm)

All components are Through-Hole Technology (THT), except SMD parts already populated on the Raspberry Pi Pico 2 (RP2350) and Raspberry Pi Pico (RP2040) modules.

## 1. 9V Pedalboard Power Supply
- 1x DC Barrel Jack 2.1 x 5.5 mm, **fully isolated plastic** (Boss center-negative)
- 1x PTC Resettable Fuse (`RXEF050` or `RXEF065`)
- 1x Schottky Diode `1N5822` (DO-201AD, reverse polarity protection)
- 1x TVS Diode `P6KE12A` (DO-15, overvoltage protection)
- 1x Buck Converter `Recom R-78E5.0-1.0` or `Traco TSR 1-2450` (9V -> 5V_MAIN, 1A)
- 1x 3.3V LDO `LD1117V33` (TO-220, 5V_MAIN -> 3V3_PERIPH; Pin 1=GND, 2=VOUT, 3=VIN)
- 2x Schottky Diode `1N5819` (DO-41, `5V_MAIN -> VSYS` isolation for both Picos)
- 1x Electrolytic Cap `100-220 uF / 25V` (9V_PROT)
- 1x Electrolytic Cap `47-100 uF / 16V` (5V_MAIN)
- 1x Electrolytic Cap `10-22 uF / 10V` (3V3_PERIPH)
- 3x Ceramic Cap `100 nF / 50V`

## 2. Mainboard Section (RP2350)
- 1x Raspberry Pi Pico 2 (RP2350) + 2x 20-pin female headers
- 1x SSD1309 2.42" 128x64 4-Wire SPI OLED Module (powered from `3V3_PERIPH`)
- 1x 3.3V Micro-SD SPI Breakout (no 5V regulator/shifter, powered from `3V3_PERIPH`)
- 2x DIN-5 180 deg MIDI Jacks (IN / OUT)
- 1x Optocoupler `H11L1M` (DIP-6) or `6N138` (DIP-8) + DIP socket
- 1x Buffer IC `74HC125N` or `74AHC125N` (DIP-14) + DIP-14 socket
- 1x Diode `1N4148` (antiparallel across MIDI IN LED)
- 1x `10 Ohm` (0.25W, MIDI OUT Pin 4 to `3V3_PERIPH`, CA-033)
- 1x `33 Ohm` (0.25W, MIDI OUT Pin 5 to buffer output, CA-033)
- 1x `220 Ohm` (0.25W, MIDI IN Pin 4)
- 1x `470 Ohm` or `1 kOhm` (0.25W, MIDI IN optocoupler output pull-up to `3V3_PICO`)
- 2x `470 Ohm` or `1 kOhm` (0.25W, `UART1` inter-MCU series protection)
- 2x `10 kOhm` (0.25W, Micro-SD `MISO` & `CS` pull-ups to `3V3_PERIPH`)
- 2x Electrolytic Cap `10-47 uF / 10V` (directly at OLED & Micro-SD)
- 4x Ceramic Cap `100 nF / 50V` (OLED, Micro-SD, Optocoupler, `74HC125N`)

## 3. UI Section (RP2040, Option B Frontpanel)
- 1x Raspberry Pi Pico (RP2040) + 2x 20-pin female headers
- 1x `74HC595N` (DIP-16) + DIP-16 socket (8 performance LEDs)
- 2x `74HC165N` (DIP-16) + 2x DIP-16 sockets (16 panel buttons)
- 2x Resistor Network `10 kOhm` SIL-9 bussed (e.g. `4609X-101-103LF`)
- 8x 3 mm Diffused LEDs (5x Yellow/Amber, 1x Green, 2x Red)
- 8x `330-680 Ohm` (0.25W, LED current limiting, 3-6 mA/LED)
- 6x Bourns `PEC11R` Rotary Encoders with Push Switch + Knobs
- 8x `12x12 mm` Tactile Switches (unlit, performance row)
- 2x Tactile Switches (`BACK`, `EDIT/MENU`)
- 4x 6.35 mm Mono TS Jacks (or 2x Stereo TRS) for `FS1`-`FS4` (GND-referenced)
- 4x `10 kOhm` (0.25W, `FS1`-`FS4` pull-ups)
- 4x `1 kOhm` (0.25W, `FS1`-`FS4` series ESD/debounce)
- 7x Ceramic Cap `100 nF / 50V` (3x shift registers + 4x `FS1`-`FS4`)
- 12x Ceramic Cap `10 nF / 50V` (`PEC11R` A/B hardware debounce)

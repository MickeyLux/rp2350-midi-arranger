# Inter-MCU UART Protocol (RP2350 <-> RP2040)

* **Physical Layer:** `RP2350 UART1 (GP8/GP9)` <-> `470R-1kR` <-> `RP2040 UART0 (GP1/GP0)`, shared `GND`, no `3.3V` bridge.
* **Baud Rate:** `230400` baud, 8N1.
* **Framing:** Compact binary frames with `0xAA 0x55` sync header, message type, payload length, payload bytes, and `CRC-8` (polynomial `0x07`).

See `shared/protocol/UiProtocol.hpp` for exact byte definitions.

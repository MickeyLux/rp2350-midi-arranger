# Inter-MCU UART Protocol (RP2350 <-> RP2040)

* **Physical Layer:** `RP2350 UART1 (GP8/GP9)` <-> `470R-1kR` series resistors <-> `RP2040 UART0 (GP1/GP0)`, shared `GND`, no `3.3V` bridge.
* **Baud Rate:** `230400` baud, 8N1, no hardware flow control.
* **Framing:** Compact zero-allocation binary frames (`5..21` bytes):

| Byte Offset | Field | Size | Description |
| :--- | :--- | :--- | :--- |
| `0` | `Sync0` | 1 | `0xAA` |
| `1` | `Sync1` | 1 | `0x55` |
| `2` | `Type` | 1 | `UiMsgType` |
| `3` | `Length` | 1 | Payload length `L` (`0..16`) |
| `4 .. 4+L-1` | `Payload` | `L` | Message-specific payload bytes |
| `4+L` | `CRC-8` | 1 | CRC-8 (polynomial `0x07`, init `0x00`) over `[Type, Length, Payload...]` |

## Message Payloads

| `UiMsgType` | ID | Direction | Length | Payload Layout |
| :--- | :--- | :--- | :--- | :--- |
| `ButtonEvent` | `0x01` | RP2040 -> RP2350 | 3 | `[0]=button_index (0..15)`, `[1]=ButtonAction (0=Pressed, 1=Released, 2=LongHold)`, `[2]=modifiers (bit 0 = ShiftMenu held)` |
| `EncoderDelta` | `0x02` | RP2040 -> RP2350 | 2 | `[0]=encoder_index (0..5)`, `[1]=int8_t signed detent delta` |
| `FootswitchEvent` | `0x03` | RP2040 -> RP2350 | 2 | `[0]=4-bit active-HIGH switch_mask (FS1..FS4)`, `[1]=flags (bit 0 = long_hold)` |
| `Heartbeat` | `0x04` | RP2040 -> RP2350 | 4 | `[0]=seq`, `[1]=panel_buttons_lo`, `[2]=panel_buttons_hi`, `[3]=footswitch_mask` |
| `SetLeds` | `0x81` | RP2350 -> RP2040 | 2 | `[0]=steady_led_mask`, `[1]=blink_led_mask` (2 Hz blink overrides steady) |
| `RequestSync` | `0x82` | RP2350 -> RP2040 | 0 | Requests immediate `Heartbeat` switch snapshot |

See `shared/protocol/UiProtocol.hpp` for exact definitions, codecs, and `UiFrameParser`.

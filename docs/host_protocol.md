# Host protocol (v1)

Binary protocol for driving STS and SCS servos from a host computer (e.g. a ROS 2 driver) over the USB serial port at **921600 baud**. Debug text shares the port; the host skips anything outside a valid frame.

Code: `src/host_protocol.h` (framing, no Arduino), `src/host_link.h` (firmware side), `tools/host_link.py` (test client).

## Frame

```
A5 5A | type u8 | len u8 | payload[len] | crc16 u16
```

- Multi-byte values are little-endian.
- crc16 is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over type, len and payload.

## Messages

| Type | Name | Payload |
|---|---|---|
| 0x01 | ping | (empty) |
| 0x81 | info | version u8, n u8, n × (id u8, family u8: 0 STS, 1 SCS) from the last scan |
| 0x02 | command | seq u8, flags u8, n u8, n × (id u8, goal u16) |
| 0x82 | state | seq u8, flags u8 (bit 0 failsafe latched), n u8, n × 11 bytes (below) |
| 0x03 | read_register | id u8, addr u8, len u8 (1–64) |
| 0x83 | register_value | id u8, addr u8, ok u8, data[len] |
| 0x04 | write_register | id u8, addr u8, data[1–8] |
| 0x84 | register_written | id u8, addr u8, ok u8 |
| 0x05 | configure_failsafe | timeout_ms u16 (≥ 20), hold_torque_limit u16 (0–1000), n u8, full-torque IDs [n] |
| 0x85 | failsafe_configured | ok u8 |
| 0x7F | error | code u8 (1 bad length, 2 unknown type, 3 too many servos), request type u8 |

Per-servo `state` bytes: id u8, ok u8, position u16 (STS 0–4095, SCS 0–1023), speed i16 (steps/s), load i16 (±1000), voltage u8 (0.1 V), temperature u8 (°C), status u8 (alarm bits).

## Command cycle

One `command` → sync-write goals → torque change if needed → read state → one `state` reply. Up to 10 servos.

Each servo is handled by the family servo-buddy detected for it, and families can share a bus. STS servos are read with one sync read; SCS servos are read one at a time (they may not support sync read). `state` values are already decoded; `read_register` and `write_register` use raw bytes in the servo's own byte order (STS little-endian, SCS big-endian).

- `flags` bit 0 = torque on; bit 1 = clear failsafe. With torque off, goals are not written (writing a goal turns STS torque on).
- When turning torque on, send each servo's present position as its goal, or the servo jumps.
- While commands keep arriving (within 500 ms), the web UI stops polling the bus and shows the host's readings instead.
- EEPROM registers (IDs, limits, offsets) need the lock register (STS 55, SCS 48) written to 0 first and back to 1 after.

## Failsafe (link loss)

Hold lightly instead of going limp. If no `command` arrives for `timeout_ms` (default 250) and the host had torque on:

1. Each torqued servo's goal is set to the position it just read (not its last goal), so unsupervised moves stop.
2. STS only: its torque limit (register 48) is lowered to `hold_torque_limit` (default 400 of 1000): enough to hold the arm up, low enough to yield when pressing on something. The previous limit is saved.
3. Full-torque IDs (e.g. the gripper) keep their torque, so a held can does not drop.
4. The failsafe latches: `state` replies carry flag bit 0, and nothing is written until a `command` with the clear flag arrives. Clearing restores the saved torque limits, then applies that command, so it must carry present positions as goals.

SCS servos have no torque limit at register 48 (it is their EEPROM lock), so they only freeze and latch.

Going fully limp is left to a separate e-stop.


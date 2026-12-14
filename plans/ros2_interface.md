# ROS 2 Interface — Plan

Status: **proposal, awaiting approval.** Phase 0 is done for the STS servos (results in the handoff). The only code changes so far are fixes found in Phase 0: two in `lib/nerd-bus-servo` (a missing include, and reading the bus in chunks) and the generic `tools/record_play.py`. No Phase 1 code has been written.

Goal: an optional ROS 2 interface to servo-buddy over USB, driving the servos at a steady 100 Hz, while the web UI keeps working. Without a host on USB, the firmware behaves exactly as it does today.

servo-buddy is a general-purpose board (see README). This plan covers only generic servo features. Robots choose values through configuration, and robot-specific files stay in the robot's repo.

Builds on the `host-protocol` branch (`docs/host_protocol.md`, `src/host_protocol.h`, `src/host_link.h`, `tools/host_link.py`) and on the driver now in so-arm (`so_arm_hardware`). Both are tested only without hardware.

## Handoff (2026-12-14, desktop → lab Mac)

**Where things stand**
- Decided: the driver lives in this repo; the repo stays generic; the e-stop knows nothing about what triggers it.
- Decided (2026-12-14): no raw register access in the host protocol. Register addresses and byte order differ between servo types, so the host uses typed messages and the firmware maps them per type. v2 removes `read_register` / `write_register` and adds `set_torque_limit`.
- Decided (2026-12-14): servo names set in the web UI are available everywhere. v2 adds `get_name`, and the driver shows the names in ROS (G4, moved forward from after Mar 13).
- Decided (2026-12-14): the web UI's safety settings are the upper bound. The firmware caps any torque limit from the host at the servo's EEPROM max torque.
- Decided (2026-12-14): range (angle) limits are visible and configurable from outside the board, all the way to ROS. The servo enforces them; there are no redundant checks in the firmware or the driver. A goal back into range from outside it is allowed.
- Decided (2026-12-14): limits are configuration, not a service. They live in a per-servo config file that the robot's repo owns, are applied when the driver activates, and can be changed live through ROS parameters. The web UI gets a "Download config" action that exports the same file, so changes made in the web UI can be carried back into the robot's config.
- Decided (2026-12-14, was Q10): the driver pushes every value that is configured in the servo config file (names and limits) to the board, at activate and on live change. A value left out of the file is not touched, so the board keeps what the web UI set.
- The rest of this plan awaits approval. No Phase 1+ code has been written.
- `host-protocol` (this repo) and `host-protocol` in `lib/nerd-bus-servo` are both on GitHub. The v1 firmware has been flashed and tested on the lab Mac with six STS servos (see the Phase 0 results below).
- `tools/record_play.py` records servo positions by hand (torque off) and plays them back (torque on, eased start, stall stop, Ctrl-C hands over to the failsafe). Tried on the six STS servos: a pick-and-place recorded by hand played back well. Ideas for later: keypoints instead of a continuous stream, and letting some servos be driven separately from the recording.

**Lab setup**
- `git clone --recurse-submodules -b host-protocol git@github.com:berickson/nerd-servo-buddy.git`
- Copy `src/wifi_credentials.h` over (it is gitignored), or start from `src/wifi_credentials.h.example`.
- Install PlatformIO and pyserial. On the lab Mac, `pio` comes from the VS Code extension and is linked into `~/.local/bin` (on PATH through `~/.zshrc`); pyserial is installed for Homebrew's `python3` with `pip install --user --break-system-packages`. Claude runs `pio` only when the user asks.
- The USB monitor speed is now 921600 (G10).

**Still to do in Phase 0:** the SCS0009 rig (timing, and that SCS servos read one at a time still fit); the failsafe trip (Ctrl-C, `kill -9`, unplug USB) and `release`; STS current units (register 69); load and current under a held load versus free.

**Phase 0 steps, with the adapter connected and no servos attached** (done; results below)
1. Flash: `pio run -t upload --upload-port $P`.
2. Run `python3 tools/host_link.py $P ping`. Expect protocol v1 and an empty servo list.
3. Check that the web UI at servo-buddy.local loads with no servos.
4. G7: does opening the port reset the board? Watch for the boot text, or run `ping` twice in a row and see whether the second one waits through boot.
5. Time `ping` round trips. This gives the USB-only part of the §4 budget.
6. Note that `command` with 0 servos returns error 3, which is expected. Tests that need servos (monitor, hold, failsafe, current units, soak) wait until servos are attached: SCS0009 first, then the STS servos.

**Phase 0 results without servos (2026-12-14, lab M5 Mac, ESP32-D0WD-V3, espressif32 platform 9.0.0)**
- Build: failed at first on this platform. `lib/nerd-bus-servo/servo_bus_api.h` used `std::optional` and `std::vector` without including them; the desktop's older toolchain included them indirectly. Fixed by adding `#include <optional>` and `#include <vector>`. After that the build and the flash succeeded (flash 89.2%, RAM 18.8%).
- 1. Flashed over `/dev/cu.usbserial-0001`.
- 2. `ping` → `protocol v1, servos {}`. The first `ping` right after flashing timed out because the board was still booting; later pings all answered.
- 3. Web UI: `/` returns 200 (58 KB, "Servo Buddy"); `/api/status_all` → `{"servos":[]}`. By IP the page loads in 0.4–0.7 s. By `servo-buddy.local`, command-line tools such as curl wait 5 s for an IPv6 (AAAA) mDNS answer the board never gives; with `curl -4` the lookup takes 3 ms. The board's Wi-Fi power saving gives 60–300 ms ICMP ping times, and the first request after idle can be slow.
- 4. G7: **opening the port does not reset the board** (pyserial default open; first reply 61 ms; no boot text; the same when back to back). Opening with DTR and RTS set low before `open()` *does* reset it (boot ROM text, first reply after 3.5 s), so the driver should keep pyserial's default line handling.
- 5. `ping` round trip, port held open, n = 2000: min 0.69, **p50 1.00, p90 1.09, p99 1.88**, max 2.51 ms. This is the fixed USB, bridge and wake-up cost for a small frame. It fits the §4 estimate (bridge 1–2 ms plus wake-up ≤1 ms), with the lower end confirmed.
- 6. `command` with 0 servos → error 3 (request type 0x02), as expected.
- Extra (G6): `command` naming one absent ID, torque off, n = 200: p50 6.00, p99 7.13 ms, `ok=0`. About 5 ms of that is the fixed `sync_read_block` timeout, so one missing servo alone would push the cycle past the 7 ms p99 target. This supports the G6 change (timeout scaled to servo count) and dropping dead servos from the cycle (§4 Design 4).

**Phase 0 results with six STS servos (2026-12-14, same setup; IDs 1–6 found by a web rescan, 11.9–12.0 V, 19–24 °C, no alarms, return delay register 7 = 0 on all)**
- `ping` lists all six as STS. The web UI shows them too.
- `command` with torque off (no goals written, nothing moves), port held open:

  | Servos | p50 | p99 | min |
  |---|---|---|---|
  | 1 | 3.01 | 4.11 | 2.35 |
  | 2 | 4.00 | 5.07 | 3.39 |
  | 3 | 5.00 | 6.20 | 4.40 |
  | 4 | 6.02 | 7.25 | 5.31 |
  | 5 | 7.00 | 8.30 | 6.33 |
  | 6 | 8.01 | 9.36 | 7.07 |

  6 servos, n = 3000: p50 8.01, p99 9.33, p99.9 9.66, max 11.02 ms; 13 of 18,000 servo reads came back `ok=0`.
- **The cycle costs about 2 ms fixed plus 1.0 ms per servo**, against the §4 estimate of ~0.25 ms per servo on the bus. A single-servo `read_register` also costs ~1 ms more than `ping`, whatever its length (1, 10 or 15 bytes). Every timing lands near a whole millisecond.
- **6 STS servos miss the 100 Hz budget as is**: p99 is 9.3 ms with torque off, before the goal sync write, against the 7 ms target.
- The occasional `ok=0` fits the fixed 5 ms `sync_read_block` timeout: with ~1 ms per servo the sixth reply lands near or past 5 ms (G6).
- **Cause, from temporary `micros()` timing on the board** (temporary code in `src/host_link.h` and `lib/nerd-bus-servo/servo_bus_api.h`, removed after measuring). 6 servos, torque off:

  | On the board | µs from start of `handle_command` |
  |---|---|
  | Bus mutex taken | ~135 |
  | Sync-read request sent, echo consumed | +46 |
  | Replies parsed: id1 270–720, id2 745–1105, … id6 2260–2610 (from request) | each ~350 µs |
  | `read_states` done | ~3050 |
  | `state` handed to `Serial` | ~3160 |

  - **The servos answer quickly; the firmware reads the bytes slowly.** Each 16-byte reply takes ~160 µs on the wire, but the parse loop spends ~350 µs per reply, about 24 µs per `HardwareSerial::read()` call. Up to 54 bytes pile up unread (`maxavail=54`). The 96 reply bytes need ~1 ms on the wire and ~2.35 ms to read. Fix: read whatever is available in one `readBytes()` call instead of byte by byte, in `sync_read_block`, `consume_echo` and the single-servo read path. Expected sync read for 6 servos: ~1.2–1.4 ms instead of ~2.6 ms.
  - **About 2.9 ms is outside the handler**: command in over USB (~0.3 ms), the `vTaskDelay(1)` poll (≤1 ms), the 75-byte `state` out at 921600 (~0.8 ms) and the CP2102 USB bridge (1 ms USB frames). `Serial.onReceive` wake-up (§4 Design 8) would remove most of the poll wait.
  - **The host's read loop matters.** With a non-blocking read loop (`timeout=0`, poll), the host round trip is p50 2.0 ms for 1 servo and p50 6.0 / p99 7.0 ms for 6 servos. That is 1–2 ms less than `tools/host_link.py`, which reads with a blocking `read()` and a 0.1 s timeout. The C++ driver should read without blocking waits.
  - **After the chunked-read fix** (`consume_echo` and `sync_read_block` in `lib/nerd-bus-servo/servo_bus_api.h` read everything available with one `read(buffer, size)` call; `read_response` already did). Torque off, non-blocking host loop:

    | Servos | p50 | p99 | p99.9 | max | Not-ok reads |
    |---|---|---|---|---|---|
    | 1 | 2.00 | 3.25 | 3.83 | 3.83 | 0 / 500 |
    | 2 | 3.00 | 3.92 | 4.07 | 4.07 | 0 / 1000 |
    | 3 | 3.03 | 4.15 | 4.57 | 4.57 | 0 / 1500 |
    | 4 | 4.00 | 5.19 | 5.30 | 5.30 | 0 / 2000 |
    | 5 | 4.01 | 5.58 | 6.08 | 6.08 | 0 / 2500 |
    | 6 (n = 3000) | **5.00** | **6.16** | 6.43 | 6.46 | **0 / 18000** |

    On the board for 6 servos: `handle_command` 1.86 ms (was 3.16); replies now land every ~185 µs (16 bytes plus the servo's turnaround), so the sync read is limited by the bus, not by the CPU. The first reply comes ~350 µs after the request. Not one 6-servo cycle passed 7 ms.
  - **Torque on** (same firmware; arm resting in a stable pose; goals = positions just read, never changed; abort on > 40 ticks drift or 3 missed reads; torque off at the end). 6 servos, n = 2995 after the first 5 cycles: **p50 5.03, p99 6.73**, p99.9 7.07, max 7.76 ms; 4 cycles over 7 ms; 0 not-ok reads. Every servo stayed at its start position (0 ticks of drift) and load read 0, as expected for an arm at rest. This meets the 7 ms p99 target with ~0.3 ms to spare; `Serial.onReceive` (§4 Design 8) is the next saving and is worth doing in Phase 1.
  - Adapter: CP2102 USB-to-UART (VID 0x10C4, PID 0xEA60).
- **Torque cap check (servo 1, STS, torque off throughout, all registers restored).** With EEPROM max torque (register 16) temporarily lowered from 1000 to 500, writing the RAM torque limit (register 48) as 600 and as 1000 read back unchanged. **The servo does not clamp register 48 to register 16**; register 16 only sets the power-up value. So the firmware cap in `set_torque_limit` is what keeps the host under the web UI's max torque. (A read-back shows the stored value, not the torque actually delivered; that would need a load test.)
  - Side finding: the v1 `write_register` handler waits only 20 ms for the servo's ack. An EEPROM write that changes the value took longer, so the handler reported failure although the write had taken effect. v2 removes `write_register`; any firmware path that writes EEPROM should allow ≥ 50 ms, as the library's own EEPROM helpers do.

## 0. Requirements

| Requirement | Where |
|---|---|
| One ROS 2 driver, in this repo (decided) | §3 |
| Link-loss failsafe as built: hold position, lower the torque limit (400/1000 by default), leave the torque limit of listed IDs unchanged, latched until the host clears it | §1, §4 |
| Torque-off / e-stop from ROS. The driver knows nothing about what sends it | §3, §4 |
| Load and current per servo at 100 Hz | §3, §4 |
| Voltage and temperature in diagnostics, with thresholds set by the user | §3 |
| Steady 100 Hz; STS and SCS (e.g. SCS0009) | §4 |

**First user:** so-arm (SO-101, six STS servos), on ROS 2 Jazzy in Docker on red-crash. It sets the schedule: test run Sat 2027-02-13, contest Sat 2027-03-13. Its first lab session starts 2026-12-14 (M2 laptop with `serial_bridge.py`).

---

## 1. What exists, and what's missing

**Fits as is**
- Framing (magic, len, CRC-16) that skips debug text. `src/host_protocol.h` has no Arduino code, so the driver can include it directly.
- One `command` gives one `state` reply. Every cycle carries position, speed, load, voltage, temperature and alarm bits.
- Mixed STS and SCS servos, up to 10 per command.
- (`read_register` / `write_register` exist in v1 but are removed in v2; see the decision in the handoff.)
- **The failsafe**: freeze, lower the torque limit, and latch until a command sets the clear flag. IDs listed in `configure_failsafe` keep their torque limit unchanged; the firmware never raises a limit.
- `host_is_active()` pauses web polling, and the web UI shows the host's readings.
- `so_arm_hardware` already has:
  - a ros2_control plugin, calibration loading and goal clamping;
  - torque limits, `configure_failsafe`, and clearing the failsafe on re-activate;
  - serial and `tcp://` transport;
  - `calibrate.py`, `fake_board.py` and `serial_bridge.py`.

**Doesn't fit, or is missing**

| # | Gap | Effect | Needed by Feb 13 |
|---|---|---|---|
| G3 | `handle_command` calls `type_of()` before taking the mutex, while `ping_all` deletes `servos[]` | Use-after-free if a command arrives during a scan | Yes |
| G11 | `so_arm_hardware` keeps its own copy of `host_protocol.h` and has robot-specific parameters (`gripper_torque_limit`, `gripper_joint`) | Two drivers drift apart; robot-specific code in the driver | Yes (§3) |
| G12 | A torque-off `command` writes nothing while the failsafe is latched | No e-stop during a failsafe hold | Yes |
| G13 | `state` has no current. STS current is at register 69, outside the 10-byte read | No current at 100 Hz | Yes |
| G2 | `host_torque_state` cache is not cleared when the web UI changes torque | After a handover, needed torque writes can be skipped | Yes |
| G6 | A missing STS servo costs the 5 ms `sync_read_block` timeout on every cycle | One dead servo breaks 100 Hz for all of them | Yes |
| G15 | The bus reads were one `HardwareSerial::read()` call per byte (~24 µs each), slower than the bus delivers | 6-servo cycle p99 9.3 ms | Fixed in Phase 0 (chunked reads in `lib/nerd-bus-servo`): p99 6.2 ms torque off, 6.7 ms torque on |
| G14 | Robot-specific wording: `docs/host_protocol.md` ("hold the arm up", "the gripper", "a held can"), `src/host_link.h` comments, and the name `full_torque_ids` | Goes against the general-purpose scope | Yes (rename to `keep_torque_ids`) |
| G7 | Opening the port may reset the ESP32 (DTR/RTS). `setup()` then waits up to 10 s for Wi-Fi | 10–12 s outage on connect | Measured: a default pyserial open does **not** reset it; opening with DTR/RTS set low does. Nothing to fix; the driver keeps the default open |
| G1 | Web endpoints can still move servos, change torque, write EEPROM and rescan while the host is in control | The web UI and ROS fight over goals; bus stalls of up to 50 ms | Yes (small) |
| G5 | No firmware link statistics | Diagnostics see only the host side | Nice to have |
| G4 | The host cannot read servo names (NVS) | ROS cannot show the names set in the web UI | Yes (decided 2026-12-14) |
| G9 | The torque flag applies to the whole command, not to each servo | Torque cannot be turned off on one servo only | Not planned (Q3) |
| G10 | USB baud changed from 115200 to 921600 | Serial monitors set to 115200 show garbage. The README should say so | Docs |

---

## 2. Sharing the bus with the web UI

Rule: **only one controller writes to the bus at a time; anyone can read.** The host is in control when `host_is_active()` is true (a command within the last 500 ms) or when the failsafe is latched.

| State | Web UI | Host |
|---|---|---|
| No host (today's behaviour) | Everything works as today | — |
| Host connected, not commanding | Everything works as today | Its reads share the mutex |
| Host in control | Readings come from the host's state stream. Motion, torque, stop, set ID, angle limits, tuning, safety, torque limit, rescan and mouse test return `409 {"error":"host in control"}`. **Names stay editable**, because they only touch NVS. A banner reads "USB host in control" | Owns all bus writes |
| Failsafe latched, host gone | Banner shows "Failsafe holding — release". The button sends the same clear as the host, then torque off | The next command must set the clear flag |

Firmware changes:
1. A single `web_may_write()` check at the top of every write endpoint in `connect.h` (G1).
2. `/api/status_all` gains `"host":{"active":bool,"failsafe":bool}`, and `web_page.h` shows the banner. With no host, `active` is always false, so the UI is unchanged.
3. Set every entry of `host_torque_state` to `unknown` when the host stops being in control, and on every web torque write (G2).
4. Look up servo types after taking the mutex. During a scan, reply with a new error code `busy` (G3).

---

## 3. The ROS 2 driver

### Ownership: this repo (decided)
`so_arm_hardware`'s C++ moves here and is made generic.

| This repo (nerd-servo-buddy) | Robot repos (e.g. so-arm) |
|---|---|
| Firmware, `docs/host_protocol.md`, `src/host_protocol.h` (the only copy) | URDF/xacro, controllers, bringup and launch |
| `ros2/nerd_servo_buddy_driver`: ros2_control plugin `ServoBuddySystem`, transport, auxiliary node | Calibration file, per-joint torque limits, which joints keep their torque in the failsafe, diagnostics thresholds |
| `ros2/nerd_servo_buddy_interfaces` (srv, msg) | Whatever triggers or clears the e-stop |
| `tools/`: `host_link.py` (with TCP support merged back), `calibrate.py`, `fake_board.py`, `serial_bridge.py` | — |

Making it generic means replacing `gripper_torque_limit`, `gripper_joint` and `is_gripper` with per-joint settings in the joint config: `torque_limit`, `keep_torque_in_failsafe`, and the clamp range. The joints are whatever the `<ros2_control>` block lists.

so-arm then:
- adds nerd-servo-buddy as a submodule;
- changes its `<plugin>` to `nerd_servo_buddy_driver/ServoBuddySystem`;
- moves its gripper settings into its own joint config;
- adds `effort` and `current` state interfaces to its xacro;
- deletes `so_arm_hardware`'s C++.

**Deadline fallback:** if the move isn't merged and verified on hardware by **Fri 2027-01-22**, so-arm's Feb 13 run uses `so_arm_hardware`, updated in place for protocol v2, and the move happens after March 13.

### Packages

```
ros2/
  nerd_servo_buddy_interfaces/   # ServoState(Array).msg
  nerd_servo_buddy_driver/
    src/servo_buddy_system.cpp   # ros2_control SystemInterface
    src/transport.cpp            # serial or tcp://
    src/aux_node.cpp             # e-stop, query, parameters, diagnostics
    config/example.yaml          # generic example: a few servos, no robot
    test/                        # gtest against tools/fake_board.py
```

CMake points the include path at `../../src/host_protocol.h`, so the header is never copied. Built with `colcon`; PlatformIO ignores `ros2/`. Targets Jazzy and should also build on Lyrical.

The plugin starts a small `servo_buddy` node on its own executor thread. That node holds the adapters below. Only the plugin process touches the port.

### Adapters

**Control (ros2_control)**
- Per joint:
  - command interface: `position`;
  - state interfaces: `position`, `velocity`, `effort` (load) and `current` (A).
- `current` appears on `/dynamic_joint_states`.
- Activate: read present positions, send them as goals, torque on, and clear any latched failsafe.
- Deactivate: torque off.

**E-stop**
- Topic `~/estop` (`std_msgs/Empty`). Any message turns torque off on every servo on the next cycle, even while the failsafe is latched (G12).
- The e-stop then stays latched in the driver: goals are ignored and torque stays off.
- `~/clear_estop` (`std_srvs/Trigger`) clears it only. Torque comes back only by re-activating the hardware component, which sends present positions as goals.
- If the driver is dead, ROS cannot reach the servos. The firmware failsafe holds them, and cutting servo power is the last resort.

**Query**
- `~/servo_states` (`ServoStateArray`: id, name, ok, min and max limit, raw position, load, current, voltage, temperature, alarm bits) at 10 Hz.

**Parameters**
- Static: port, the joint config file and its per-joint settings.
- Dynamic:
  - `failsafe.timeout_ms`, `failsafe.hold_torque_limit` and `failsafe.keep_torque_joints` are sent with `configure_failsafe`;
  - `<joint>.torque_limit` (0–1000) is sent with `set_torque_limit`. The firmware caps it at the servo's EEPROM max torque and writes it to the right place for the servo type; the driver logs a warning when the reply says `capped`; servos without a torque limit (SCS) reply `unsupported`, and the driver logs it once.
- **Servo config file** (generic, keyed by servo ID; the robot's joint file maps joints to IDs). One entry per servo: `name`, `min_limit`, `max_limit` in raw position units. Example:
  ```yaml
  servos:
    1: {name: base, min_limit: 800, max_limit: 3200}
    2: {name: shoulder, min_limit: 784, max_limit: 3250}
  ```
  It is the same format the web UI's "Download config" produces, so a downloaded file can replace the robot's copy as is.
- Every key is optional. Only configured values are pushed; a key left out leaves the board's value alone.
- **At activate:** read each servo's name and limits with `get_name` and `get_limits`; for any configured value that differs, write it with `set_name` or `set_limits` (EEPROM and board flash are written only on a difference). Torque is still off at this point.
- **Live:** `servo_<id>.name`, `servo_<id>.min_limit` and `servo_<id>.max_limit` are dynamic parameters. A name change sends `set_name`; a limit change sends `set_limits` and then re-reads with `get_limits`. The EEPROM write holds the bus ~50 ms, about 5 missed cycles, well inside the 250 ms failsafe; the driver counts them as usual. If a new limit is narrowed past a servo's current goal while torque is on, the servo moves to the new limit, as it would for any goal past a limit.
- The limits actually on the servos are published in `~/servo_states`, so a mismatch with the file is visible.
- Other EEPROM settings (ID, offsets, tuning, safety) stay in the web UI.

**Web UI: "Download config"**
- A button and `GET /api/config.yaml` export the servo config file above for every servo found: ID, name and the limits read from the servo.
- Carrying web UI changes into ROS is then: download, replace the robot's servo config file, commit. Without that step, the next driver activate writes the file's limits back over any limit changed in the web UI, so the web UI shows a note when a host has been active since boot.

**Diagnostics** (`diagnostic_updater`, `/diagnostics` at 1 Hz)
- Values come from the 100 Hz state stream and are aggregated over each 1 s window (min, max, count). A short sag or spike between publishes is still reported.
- Per servo, labelled with its board name (from `get_name` at activate) and ID: comms OK ratio, max temperature, min and max voltage, decoded alarm bits, and peak load and current.
- Supply: the minimum voltage across all servos.
- WARN and ERROR thresholds for supply voltage (low and high) and temperature are parameters.
  - Default: no voltage thresholds, because supplies vary.
  - Temperature defaults: WARN at 55 °C, ERROR at 65 °C (the servo's own limit is 70 °C).
  - A robot sets its own values; for example, so-arm would set 3S-pack thresholds.
- Comms: WARN on any `ok=0` in the window, ERROR when a servo is dropped from the cycle (G6).
- Link: achieved rate, round trip p50/p99/max, missed deadlines, CRC errors, failsafe and e-stop state, firmware protocol version, and firmware `stats` (G5) when present.

---

## 4. Holding 100 Hz

### Protocol v2 (driver and firmware change together; the driver refuses v1)

| Change | Why |
|---|---|
| State read becomes registers 56–70 (15 bytes). Per-servo `state` grows from 11 to 14 bytes by adding current u16 (STS raw units, about 6.5 mA each, to verify; 0 on SCS) and the move flag u8 | Current at 100 Hz (G13) |
| `command` flags bit 2 = e-stop: torque off on all listed servos, **even when the failsafe is latched**. The latch is kept | E-stop (G12) |
| `configure_failsafe`: the full-torque list is renamed keep-torque. Same bytes; only the meaning is clarified (the torque limit is left as is) | G14 |
| 0x06/0x86 `stats`: CRC errors, bus timeouts per id, max handle time in µs, failsafe trips | Diagnostics (G5) |
| Error code 4 = `busy` (scan in progress) | G3 |
| Remove 0x03/0x83 `read_register` and 0x04/0x84 `write_register`. Add 0x07/0x87 `set_torque_limit`: n u8, n × (id u8, limit u16 0–1000) → n × (id u8, result u8: 0 ok, 1 no reply, 2 unsupported, 3 capped, applied u16). The firmware caps the limit at the servo's EEPROM max torque (STS register 16, the web UI's safety "max torque"), read at scan time and re-read after a web safety write, and reports the value it applied. Not applied while the failsafe is latched; the saved limit is updated instead, so clearing restores the new value | Register layouts differ by servo type; the host stays type-neutral |
| Error code 5 = `unsupported` | `set_torque_limit` on a servo type that has no torque limit |
| Add 0x08/0x88 `get_name`: id u8 → id u8, len u8, name (UTF-8, len bytes; len 0 if unnamed). Names stay stored on the board and edited in the web UI | Names available to ROS (G4) |
| Add 0x0B/0x8B `set_name`: id u8, len u8, name (UTF-8, ≤ 32 bytes) → id u8, ok u8. Stored on the board, as the web UI's name edit does; len 0 clears it | Names configurable from ROS |
| Add 0x09/0x89 `get_limits`: id u8 → id u8, ok u8, min u16, max u16 (raw position units) | Range limits visible to ROS |
| Add 0x0A/0x8A `set_limits`: id u8, min u16, max u16 → id u8, result u8 (0 ok, 1 no reply, 4 invalid: min ≥ max or out of the servo's range). The firmware writes the servo's EEPROM (unlock, write, lock; ≥ 50 ms ack timeout), the same as the web UI's angle-limit write | Range limits configurable from ROS |
| The `sync_read_block` timeout scales with the servo count instead of a fixed 5 ms | G6 |

### Budget (estimates for 6 STS servos; measured in Phase 0)

Measured on the lab Mac after the chunked-read fix: round trip p50 5.0 ms, p99 6.7 ms with torque on; on the board, `handle_command` takes 1.86 ms with torque off. The fixed cost outside the board is ~2.9 ms (USB both ways, the 1 ms poll and the CP2102's 1 ms USB frames). See the Phase 0 results in the handoff. The estimates below were made before measuring:

| Step | Time |
|---|---|
| USB `command` 27 B + `state` 93 B at 921600 | ~1.3 ms |
| USB bridge latency, both directions | ~1–2 ms |
| Host-link task wake-up (`vTaskDelay(1)`) | ≤1 ms |
| Bus sync write, 6 goals (~50 B at 1 Mbps) | ~0.5 ms |
| Bus sync read, 6 × 15 B (~140 B + return delay) | ~1.5–1.8 ms |
| **Round trip** | **~5–6.5 ms of 10 ms** |

### Design
1. **For Feb 13, keep the current single exchange per `write()`.** Move to a separate cycle thread with absolute `steady_clock` deadlines only if Phase 0 shows controller_manager overruns (round trip p99 > 7 ms). Measured p99 is 6.7 ms with torque on, so the single exchange stays. The driver must read the port without blocking waits: a blocking read loop cost 1–2 ms more in Phase 0.
2. **Auxiliary requests use only spare time.** These are `stats`, `set_torque_limit`, `configure_failsafe` and re-probes. After the state reply, one runs only if the time left in the period exceeds its measured cost; otherwise it waits.
3. **Diagnostics cost no extra bus time.** Temperature, voltage, load, current and comms status arrive with every cycle. `stats` is polled at 1 Hz, and is forced if it gets older than 2 s.
4. **Dead servos leave the cycle (G6).** After 3 consecutive `ok=0`, the servo is dropped from `command` and keeps its last goal. It is re-probed at 1 Hz, and diagnostics shows ERROR.
5. **Missed deadlines are counted, not caught up.** The 250 ms failsafe allows 25 missed cycles in a row.
6. **E-stop has priority.** It is sent in the very next `command` and skips any queued auxiliary request.
7. **No 100 Hz target over the TCP bridge.** It is for laptops where Docker can't pass USB through (e.g. the M2). Direct USB is the 100 Hz path.
8. **Firmware wake-up.** Wake the host-link task on `Serial.onReceive` instead of polling with `vTaskDelay(1)`. Phase 0 left only ~0.3 ms of margin at p99, and the poll costs up to 1 ms, so this is worth doing in Phase 1.

---

## 5. Schedule

| When | Phase | Work |
|---|---|---|
| Lab session 1 (2026-12-14; M2 + bridge) | 0. Verify as is | Run the existing host-protocol checks, plus measuring round trip p50/p99 (STS and SCS), whether opening the port resets the board (G7), STS current units, and load and current under a held load versus free |
| Jan 4–15 | 1. Firmware | Protocol v2, G1–G4, G14, the web banner, "Download config" |
| Jan 4–22 | 2. Driver | Move here and make generic; e-stop, current interface, diagnostics, dead-servo handling |
| Jan 18–29 | 3. On hardware | so-arm on red-crash (Docker, direct USB): the soak and e-stop tests (§6) |
| **Jan 30** | Freeze for Feb 13 | Bug fixes only |
| **Feb 13** | so-arm test run | — |
| Feb 14 – Mar 5 | Fixes | Fixes from the test run; `stats` and query services only if low risk |
| **Mar 6** | Freeze for Mar 13 | — |
| After Mar 13 | Deferred | A standalone node for users without ros2_control, the cycle thread if not done earlier |

Each phase is its own PR. Nothing merges until the regression checklist (§6) passes.

---

## 6. Test plan

### Off hardware (every PR)
- `test/host_protocol_test.cpp`: v2 `state` layout, the e-stop flag, `stats`, the `busy` error, and byte-for-byte checks against `docs/host_protocol.md`.
- Python ↔ C++ framing cross-check: `tools/host_link.py` encodes, and the C++ parser decodes in `--stdin` mode.
- `fake_board.py` updated to v2 (current, e-stop, failsafe latch). Driver gtests against it:
  - unit conversion and clamping;
  - e-stop while normal and while the failsafe is latched;
  - the auxiliary-request budget;
  - dropping and re-probing dead servos;
  - diagnostics thresholds with injected voltage and temperature;
  - reconnect after a simulated 12 s reboot.
- Grep check: no robot-specific words (e.g. `gripper`, `arm`, `joint` names of a specific robot) in `src/`, `docs/` or `ros2/`, except in examples marked as examples.
- so-arm `./run.sh fake` still works with the moved driver.
- `pio run` builds (run by the user).

### Web regression (no host attached, then host attached but idle)
Baseline: flash `main` and run the list. Then repeat on every firmware PR. Results must match, except for G10.

Scan and rescan; a mixed STS + SCS bus; position slider; speed and acceleration; stop; torque on/off; torque limit; angle limits; set ID (with name migration); tuning; safety config; names; mouse test mode; telemetry and alarms; OLED; AP and STA modes; `servo-buddy.local`.

### On hardware with ROS (SCS0009 rig first, then the STS servos on so-arm/red-crash)

| Test | Pass |
|---|---|
| 30 min soak at 100 Hz over direct USB, with the web page open | Rate 100 ± 0.5 Hz; round trip p99 < 7 ms; 0 missed deadlines outside EEPROM writes; 0 CRC errors |
| E-stop topic during motion | All servos have torque off within 30 ms (timed from the message to `state`); the e-stop stays latched; recovery needs re-activation, with no jump |
| E-stop while the failsafe is latched (link stopped first) | Torque goes off |
| Failsafe (Ctrl-C, `kill -9`, unplug USB) | Trips within 260 ms; servos hold at the hold limit; keep-torque IDs keep their limit; latched until re-activation |
| Load and current under a held load versus free | Clearly different at 100 Hz on `/dynamic_joint_states` |
| Supply voltage on a bench supply below the WARN, then the ERROR threshold | Diagnostics go WARN, then ERROR |
| Pull one servo's cable while running | ERROR within 1 s; the other servos stay at 100 Hz; it rejoins when reconnected |
| Web writes while ROS is in control | Every write endpoint returns 409; banner shown; no cycle-time change |
| SCS0009 rig with ROS, then with the web UI | Moves; diagnostics show `current` as not available; the web checklist passes |
| Run the web checklist again after ROS disconnects | Passes |

so-arm runs its own robot-level tests (grip detection, pack thresholds) in its repo.

---

## 7. Open questions

- **Q3 — Per-servo torque:** not planned. Is the global torque flag plus the e-stop enough?
- **Q6 — Web control during ROS:** is read-only right, or should the web UI have a "take control" button that trips the failsafe on purpose?
- **Q8 — Clean shutdown:** should the driver leave the failsafe holding, or turn torque off? (Default proposed: hold.)
- **Q9 — Effort units:** keep the fraction of max torque, or let each joint's config give a stall torque so effort is reported in N·m?

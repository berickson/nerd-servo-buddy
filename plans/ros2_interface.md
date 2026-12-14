# ROS 2 Interface — Plan

Status: **proposal, awaiting approval.** No code changed yet.

Goal: an optional ROS 2 interface to servo-buddy over USB, driving the servos at a steady 100 Hz, while the web UI keeps working. Without a host on USB, the firmware behaves exactly as it does today.

servo-buddy is a general-purpose board (see README). This plan covers only generic servo features. Robots choose values through configuration, and robot-specific files stay in the robot's repo.

Builds on the `host-protocol` branch (`docs/host_protocol.md`, `src/host_protocol.h`, `src/host_link.h`, `tools/host_link.py`) and on the driver now in so-arm (`so_arm_hardware`). Both are tested only without hardware.

## Handoff (2026-12-14, desktop → lab Mac)

**Where things stand**
- Decided: the driver lives in this repo; the repo stays generic; the e-stop knows nothing about what triggers it.
- The rest of this plan awaits approval. No Phase 1+ code has been written.
- `host-protocol` (this repo) and `host-protocol` in `lib/nerd-bus-servo` are both on GitHub. The firmware compiles but has never been flashed.

**Lab setup**
- `git clone --recurse-submodules -b host-protocol git@github.com:berickson/nerd-servo-buddy.git`
- Copy `src/wifi_credentials.h` over (it is gitignored), or start from `src/wifi_credentials.h.example`.
- Install PlatformIO and pyserial. The user runs `pio` commands; Claude does not.
- The USB monitor speed is now 921600 (G10).

**Next: Phase 0, with the adapter connected and no servos attached**
1. Flash: `pio run -t upload --upload-port $P`.
2. Run `python3 tools/host_link.py $P ping`. Expect protocol v1 and an empty servo list.
3. Check that the web UI at servo-buddy.local loads with no servos.
4. G7: does opening the port reset the board? Watch for the boot text, or run `ping` twice in a row and see whether the second one waits through boot.
5. Time `ping` round trips. This gives the USB-only part of the §4 budget.
6. Note that `command` with 0 servos returns error 3, which is expected. Tests that need servos (monitor, hold, failsafe, current units, soak) wait until servos are attached: SCS0009 first, then the STS servos.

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
- `read_register` / `write_register`. Mixed STS and SCS servos, up to 10 per command.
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
| G14 | Robot-specific wording: `docs/host_protocol.md` ("hold the arm up", "the gripper", "a held can"), `src/host_link.h` comments, and the name `full_torque_ids` | Goes against the general-purpose scope | Yes (rename to `keep_torque_ids`) |
| G7 | Opening the port may reset the ESP32 (DTR/RTS). `setup()` then waits up to 10 s for Wi-Fi | 10–12 s outage on connect | Measure in Phase 0 |
| G1 | Web endpoints can still move servos, change torque, write EEPROM and rescan while the host is in control | The web UI and ROS fight over goals; bus stalls of up to 50 ms | Yes (small) |
| G5 | No firmware link statistics | Diagnostics see only the host side | Nice to have |
| G4 | The host cannot read servo names (NVS) | ROS cannot show the names set in the web UI | After Mar 13 |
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
  nerd_servo_buddy_interfaces/   # ServoState(Array).msg, ReadRegister.srv, WriteRegister.srv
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
- `~/servo_states` (`ServoStateArray`: id, ok, raw position, load, current, voltage, temperature, alarm bits) at 10 Hz.
- `~/read_register` and `~/write_register` (raw), sent through the request queue (§4). `write_register` is refused while torque is on. After Feb 13.

**Parameters**
- Static: port, the joint config file and its per-joint settings.
- Dynamic:
  - `failsafe.timeout_ms`, `failsafe.hold_torque_limit` and `failsafe.keep_torque_joints` are sent with `configure_failsafe`;
  - `<joint>.torque_limit` writes STS register 48 (RAM).
- EEPROM settings (ID, limits, offsets) stay in the web UI.

**Diagnostics** (`diagnostic_updater`, `/diagnostics` at 1 Hz)
- Values come from the 100 Hz state stream and are aggregated over each 1 s window (min, max, count). A short sag or spike between publishes is still reported.
- Per servo: comms OK ratio, max temperature, min and max voltage, decoded alarm bits, and peak load and current.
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
| The `sync_read_block` timeout scales with the servo count instead of a fixed 5 ms | G6 |

### Budget (estimates for 6 STS servos; measure in Phase 0)

| Step | Time |
|---|---|
| USB `command` 27 B + `state` 93 B at 921600 | ~1.3 ms |
| USB bridge latency, both directions | ~1–2 ms |
| Host-link task wake-up (`vTaskDelay(1)`) | ≤1 ms |
| Bus sync write, 6 goals (~50 B at 1 Mbps) | ~0.5 ms |
| Bus sync read, 6 × 15 B (~140 B + return delay) | ~1.5–1.8 ms |
| **Round trip** | **~5–6.5 ms of 10 ms** |

### Design
1. **For Feb 13, keep the current single exchange per `write()`.** Move to a separate cycle thread with absolute `steady_clock` deadlines only if Phase 0 shows controller_manager overruns (round trip p99 > 7 ms).
2. **Auxiliary requests use only spare time.** These are `stats`, register reads and writes, `configure_failsafe` and re-probes. After the state reply, one runs only if the time left in the period exceeds its measured cost; otherwise it waits.
3. **Diagnostics cost no extra bus time.** Temperature, voltage, load, current and comms status arrive with every cycle. `stats` is polled at 1 Hz, and is forced if it gets older than 2 s.
4. **Dead servos leave the cycle (G6).** After 3 consecutive `ok=0`, the servo is dropped from `command` and keeps its last goal. It is re-probed at 1 Hz, and diagnostics shows ERROR.
5. **Missed deadlines are counted, not caught up.** The 250 ms failsafe allows 25 missed cycles in a row.
6. **E-stop has priority.** It is sent in the very next `command` and skips any queued auxiliary request.
7. **No 100 Hz target over the TCP bridge.** It is for laptops where Docker can't pass USB through (e.g. the M2). Direct USB is the 100 Hz path.
8. **Firmware wake-up.** If Phase 0 shows the 1 ms polling matters, wake the host-link task on `Serial.onReceive` instead.

---

## 5. Schedule

| When | Phase | Work |
|---|---|---|
| Lab session 1 (2026-12-14; M2 + bridge) | 0. Verify as is | Run the existing host-protocol checks, plus measuring round trip p50/p99 (STS and SCS), whether opening the port resets the board (G7), STS current units, and load and current under a held load versus free |
| Jan 4–15 | 1. Firmware | Protocol v2, G1–G3, G14, the web banner |
| Jan 4–22 | 2. Driver | Move here and make generic; e-stop, current interface, diagnostics, dead-servo handling |
| Jan 18–29 | 3. On hardware | so-arm on red-crash (Docker, direct USB): the soak and e-stop tests (§6) |
| **Jan 30** | Freeze for Feb 13 | Bug fixes only |
| **Feb 13** | so-arm test run | — |
| Feb 14 – Mar 5 | Fixes | Fixes from the test run; `stats` and query services only if low risk |
| **Mar 6** | Freeze for Mar 13 | — |
| After Mar 13 | Deferred | `get_name` (G4), a standalone node for users without ros2_control, the cycle thread if not done earlier |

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
- **Q7 — Board reset on port open (G7):** if it happens, fix it in the driver only (DTR/RTS low), or also skip the 10 s Wi-Fi wait when a host pings early?
- **Q8 — Clean shutdown:** should the driver leave the failsafe holding, or turn torque off? (Default proposed: hold.)
- **Q9 — Effort units:** keep the fraction of max torque, or let each joint's config give a stall torque so effort is reported in N·m?

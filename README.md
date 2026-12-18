# nerd-servo-buddy

Bus servo configuration and utility targeting the Waveshare ESP32 Servo Driver Expansion Board.

This is designed for getting the servos ready for your projects by setting ids, ranges, safety limits, etc. and providing a quick control interface to manually control them.

It auto detects SCS and STS style servos.

nerd-servo-buddy is a general-purpose servo board: firmware, web UI and ROS 2 integration for any project using these servos. It knows about servos, not robots. Anything specific to one robot (joint names, grippers, calibration, poses, which servos do what) belongs in that robot's own repo, as configuration passed in.

Features:

- Web-based servo control dashboard
- Auto-detect up to 253 servos
- Real-time telemetry and alarms
- Wi-Fi AP or station mode
- Mixed SC/STS servo support
- Position, speed, acceleration control
- Persistent servo names and preferences
- Angle limits and torque safety
- Set the center permanently (STS): make the present position read 2048, or clear the offset, from the Config panel or `GET /api/center?id=N&action=here|clear&limits=shift|keep`. Saved angle limits can shift with it (same physical stops) or keep their numbers; torque must be off
- RGB LED status indicator
- JSON API for programmatic access
- Binary host protocol over USB serial for driving servos from a PC or ROS 2 ([docs/host_protocol.md](docs/host_protocol.md))

How the firmware and the [nerd-bus-servo](https://github.com/berickson/nerd-bus-servo) library fit together: [docs/architecture.md](docs/architecture.md).

## Tools

Python 3 with pyserial. PORT is the board's USB serial port (for example `/dev/cu.usbserial-0001` on macOS, `/dev/ttyUSB0` on Linux).

- `tools/host_link.py PORT ping | monitor | hold | release | ...` — test client for the host protocol.
- `tools/record_play.py PORT record recordings/take1.json` then `tools/record_play.py PORT play recordings/take1.json` — move the servos by hand with torque off to record their positions, then play them back with torque on. Playback eases to the first frame, stops and holds if a servo stalls, and turns torque off at the end, so end the recording in a pose that rests on its own. Ctrl-C hands over to the firmware failsafe, which holds the servos where they are. Recordings go in `recordings/`, which git ignores.

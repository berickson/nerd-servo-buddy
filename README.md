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
- RGB LED status indicator
- JSON API for programmatic access
- Binary host protocol over USB serial for driving servos from a PC or ROS 2 ([docs/host_protocol.md](docs/host_protocol.md))

Scope
--
This is a general-purpose product: a servo board with a web UI and ROS 2 integration, usable by any project. Keep it generic.
- No robot-specific code, names, defaults or comments (no arms, grippers, joints of a particular robot, "holding a can", etc.).
- Features are described in servo terms (IDs, torque limits, positions); a robot chooses values through configuration.
- Robot-specific config, calibration and launch files live in that robot's repo (e.g. so-arm), not here.

coding conventions
--
prefer snake_case for varible names, function names, and file names. CamelCase for classes only.
Names should "read like English". So init_subsystem, instead of subsystem_init
use clarifying code instead of comments, well named constants, enums, etc.
prefer const over #define

Notes
--
The user should run Platformio commands, do not run them yourself
Plans are in the plans folder, keep them up to date


Prefer brevity in all documents

keep README.md up to doate
#!/usr/bin/env python3
"""Test client for the nerd-servo-buddy host protocol (docs/host_protocol.md).

  python3 tools/host_link.py /dev/ttyUSB0 ping
  python3 tools/host_link.py /dev/ttyUSB0 monitor 1 2 3 4 5 6   # torque off, prints state at 20 Hz
  python3 tools/host_link.py /dev/ttyUSB0 read 1 56 2            # id addr len
  python3 tools/host_link.py /dev/ttyUSB0 write 1 40 0           # id addr byte...
  python3 tools/host_link.py /dev/ttyUSB0 failsafe 250 400 6     # timeout_ms hold_torque_limit full-torque ids...
  python3 tools/host_link.py /dev/ttyUSB0 hold [--nudge 2:30]     # hold at present position; Ctrl-C trips the failsafe
  python3 tools/host_link.py /dev/ttyUSB0 release                 # clear the failsafe, torque off
"""
import argparse
import math
import struct
import sys
import time

MAGIC = b"\xA5\x5A"
PING, COMMAND, READ_REGISTER, WRITE_REGISTER, CONFIGURE_FAILSAFE = 0x01, 0x02, 0x03, 0x04, 0x05
INFO, STATE, REGISTER_VALUE, REGISTER_WRITTEN, FAILSAFE_CONFIGURED, ERROR = 0x81, 0x82, 0x83, 0x84, 0x85, 0x7F
FLAG_TORQUE, FLAG_CLEAR_FAILSAFE = 0x01, 0x02
STATE_FLAG_FAILSAFE = 0x01
FAMILIES = {0: "sts", 1: "scs"}
USB_BAUD = 921600


def crc16(data: bytes, crc: int = 0xFFFF) -> int:
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def encode(msg_type: int, payload: bytes = b"") -> bytes:
    body = bytes([msg_type, len(payload)]) + payload
    return MAGIC + body + struct.pack("<H", crc16(body))


class HostLink:
    def __init__(self, port: str, timeout: float = 0.1):
        import serial  # pyserial
        self.serial = serial.Serial(port, USB_BAUD, timeout=timeout)
        self.buffer = b""

    def request(self, msg_type: int, payload: bytes = b"") -> tuple[int, bytes]:
        self.serial.write(encode(msg_type, payload))
        deadline = time.monotonic() + self.serial.timeout
        while time.monotonic() < deadline:
            self.buffer += self.serial.read(self.serial.in_waiting or 1)
            frame = self._take_frame()
            if frame:
                return frame
        raise TimeoutError("no reply")

    def _take_frame(self):
        while True:
            start = self.buffer.find(MAGIC)
            if start < 0:
                self.buffer = self.buffer[-1:]
                return None
            self.buffer = self.buffer[start:]
            if len(self.buffer) < 6 or len(self.buffer) < 6 + self.buffer[3]:
                return None
            size = 6 + self.buffer[3]
            body, crc = self.buffer[2:size - 2], struct.unpack("<H", self.buffer[size - 2:size])[0]
            if crc16(body) != crc:
                self.buffer = self.buffer[1:]  # not a real frame start; resync
                continue
            self.buffer = self.buffer[size:]
            return body[0], body[2:]

    def ping(self):
        """Returns (protocol version, {id: "sts" | "scs"})."""
        msg_type, p = self.request(PING)
        assert msg_type == INFO, hex(msg_type)
        return p[0], {p[2 + 2 * i]: FAMILIES.get(p[3 + 2 * i], "?") for i in range(p[1])}

    def command(self, seq: int, torque: bool, goals: dict[int, int], clear_failsafe: bool = False):
        """Returns (failsafe_latched, per-servo states)."""
        flags = (FLAG_TORQUE if torque else 0) | (FLAG_CLEAR_FAILSAFE if clear_failsafe else 0)
        payload = bytes([seq & 0xFF, flags, len(goals)])
        for servo_id, goal in goals.items():
            payload += struct.pack("<BH", servo_id, goal)
        msg_type, p = self.request(COMMAND, payload)
        if msg_type == ERROR:
            raise RuntimeError(f"error code {p[0]}")
        assert msg_type == STATE and p[0] == seq & 0xFF, (hex(msg_type), p[:1])
        states = []
        for i in range(p[2]):
            servo_id, ok, pos, speed, load, volt, temp, status = struct.unpack_from("<BBHhhBBB", p, 3 + 11 * i)
            states.append(dict(id=servo_id, ok=bool(ok), pos=pos, speed=speed, load=load,
                               volts=volt / 10, temp=temp, status=status))
        return bool(p[1] & STATE_FLAG_FAILSAFE), states

    def configure_failsafe(self, timeout_ms: int, hold_torque_limit: int, full_torque_ids: list[int]) -> bool:
        payload = struct.pack("<HHB", timeout_ms, hold_torque_limit, len(full_torque_ids)) + bytes(full_torque_ids)
        msg_type, p = self.request(CONFIGURE_FAILSAFE, payload)
        assert msg_type == FAILSAFE_CONFIGURED, hex(msg_type)
        return bool(p[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("port")
    parser.add_argument("action", choices=["ping", "monitor", "read", "write", "failsafe", "hold", "release"])
    parser.add_argument("values", nargs="*", type=int)
    parser.add_argument("--nudge", help="ID:TICKS, wiggle one servo by +-TICKS while holding")
    args = parser.parse_args()
    link = HostLink(args.port)
    time.sleep(0.1)
    link.serial.reset_input_buffer()

    if args.action == "ping":
        version, servos = link.ping()
        print(f"protocol v{version}, servos {servos}")
    elif args.action == "monitor":
        ids = args.values or list(link.ping()[1])
        seq, start, count = 0, time.monotonic(), 0
        while True:
            latched, states = link.command(seq, torque=False, goals={i: 0 for i in ids})
            seq, count = seq + 1, count + 1
            line = "  ".join(f"{s['id']}:{s['pos']:4d}" if s["ok"] else f"{s['id']}:----" for s in states)
            hz = count / (time.monotonic() - start)
            v = max((s["volts"] for s in states if s["ok"]), default=0)
            t = max((s["temp"] for s in states if s["ok"]), default=0)
            fault = " FAILSAFE" if latched else ""
            sys.stdout.write(f"\r{line}   {v:.1f} V {t} C  {hz:.0f} Hz{fault} ")
            sys.stdout.flush()
            time.sleep(0.05)
    elif args.action == "read":
        servo_id, addr, length = args.values
        _, p = link.request(READ_REGISTER, bytes([servo_id, addr, length]))
        print(f"ok={p[2]} data={list(p[3:])}")
    elif args.action == "write":
        _, p = link.request(WRITE_REGISTER, bytes(args.values))
        print(f"ok={p[2]}")
    elif args.action == "failsafe":
        timeout_ms, hold_torque_limit, *full_torque_ids = args.values
        print(f"ok={link.configure_failsafe(timeout_ms, hold_torque_limit, full_torque_ids)}")
    elif args.action == "hold":
        hold(link, args.values or list(link.ping()[1]), args.nudge)
    elif args.action == "release":
        ids = args.values or list(link.ping()[1])
        latched, _ = link.command(0, torque=False, goals={i: 0 for i in ids}, clear_failsafe=True)
        print(f"torque off, failsafe latched={latched}")


def hold(link: HostLink, ids: list[int], nudge: str | None):
    """Holds the servos where they are (optionally wiggling one); Ctrl-C stops commands so the failsafe trips."""
    latched, states = link.command(0, torque=False, goals={i: 0 for i in ids})
    if latched:
        sys.exit("failsafe is latched; run 'release' first")
    home = {s["id"]: s["pos"] for s in states if s["ok"]}
    missing = set(ids) - set(home)
    if missing:
        sys.exit(f"no reply from {sorted(missing)}")
    nudge_id, nudge_ticks = map(int, nudge.split(":")) if nudge else (None, 0)
    print(f"holding {home}" + (f", wiggling {nudge_id} by +-{nudge_ticks}" if nudge else "") + "; Ctrl-C to stop")
    seq, start = 1, time.monotonic()
    try:
        while True:
            goals = dict(home)
            if nudge_id in goals:
                goals[nudge_id] += round(nudge_ticks * math.sin(2 * math.pi * (time.monotonic() - start) / 2))
            latched, states = link.command(seq, torque=True, goals=goals)
            seq += 1
            line = "  ".join(f"{s['id']}:{s['pos']:4d}" for s in states)
            sys.stdout.write(f"\r{line}  latched={latched} ")
            sys.stdout.flush()
            time.sleep(0.02)
    except KeyboardInterrupt:
        pass
    print("\nstopped sending; waiting for the failsafe")
    time.sleep(0.5)
    latched, states = link.command(seq, torque=True, goals=home)  # not cleared, so nothing is written
    print(f"failsafe latched={latched}, positions {[s['pos'] for s in states]}")
    print("servos stay held until 'release'")


if __name__ == "__main__":
    main()

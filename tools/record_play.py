#!/usr/bin/env python3
"""Record servo positions by hand, then play them back. Generic: servo IDs and raw positions only.

  python3 tools/record_play.py PORT record take.json --seconds 15      # torque off; move the servos by hand
  python3 tools/record_play.py PORT play take.json                     # torque on; follows the recording

Record: torque stays off; positions of every servo are sampled at 50 Hz after a short countdown.
Play:
  - Starts by holding each servo where it is, then eases to the recording's first frame
    (at most --ramp-speed ticks/s), so nothing jumps.
  - Follows the recording at its own timing. Each step is capped at --max-speed ticks/s per servo,
    which smooths over any glitch in the recording.
  - Stops early if a servo stops answering, the failsafe latches, or a servo lags its goal by more
    than --max-error ticks for --stall-time seconds (for example, it is blocked by something). On a
    stop it holds every servo where it is.
  - At the end, holds the last frame for --end-hold seconds, then turns torque off. Anything torque
    was holding up will drop, so end the recording in a pose that rests on its own.
  - Ctrl-C stops sending commands, so the firmware failsafe holds every servo where it is (latched,
    at a lowered torque limit). Support anything that would fall, then run host_link.py PORT release.
Range limits stored in each servo still apply to every goal.
"""
import argparse
import json
import sys
import time

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from host_link import HostLink  # noqa: E402

RATE_HZ = 50


def read_present(link, ids, seq=0):
    latched, states = link.command(seq, torque=False, goals={i: 0 for i in ids})
    present = {s["id"]: s["pos"] for s in states if s["ok"]}
    return latched, present


def record(link, ids, path, seconds, countdown):
    for n in range(countdown, 0, -1):
        print(f"recording in {n}...", flush=True)
        time.sleep(1)
    print(f"RECORDING for {seconds} s (torque off)", flush=True)
    frames, last, seq, start = [], {}, 1, time.monotonic()
    next_t = start
    while (now := time.monotonic()) - start < seconds:
        _, present = read_present(link, ids, seq)
        seq += 1
        last.update(present)  # a missed read keeps the previous value
        if len(last) == len(ids):
            frames.append({"t": round(now - start, 4), "pos": {str(i): last[i] for i in ids}})
        next_t += 1 / RATE_HZ
        time.sleep(max(0.0, next_t - time.monotonic()))
    with open(path, "w") as f:
        json.dump({"ids": ids, "rate_hz": RATE_HZ, "frames": frames}, f)
    print(f"saved {len(frames)} frames to {path}")
    if frames:
        print("first:", frames[0]["pos"], "\nlast: ", frames[-1]["pos"])


def play(link, path, ramp_speed, max_speed, max_error, stall_time, end_hold):
    data = json.load(open(path))
    ids, frames = data["ids"], data["frames"]
    if not frames:
        sys.exit("recording is empty")
    latched, present = read_present(link, ids)
    if latched:
        sys.exit("failsafe is latched; run 'host_link.py PORT release' first")
    if len(present) != len(ids):
        sys.exit(f"no reply from {sorted(set(ids) - set(present))}")

    goal = dict(present)  # first torque-on command holds everything where it is
    seq = 1
    stall_since = {i: None for i in ids}

    def step(target, speed, dt=1 / RATE_HZ):
        """Move goal toward target by at most speed*dt ticks per servo, send it, and check health."""
        nonlocal seq
        for i in ids:
            limit = max(1, round(speed * dt))
            goal[i] += max(-limit, min(limit, target[i] - goal[i]))
        latched, states = link.command(seq, torque=True, goals=goal)
        seq += 1
        if latched:
            return "failsafe latched"
        ok = {s["id"]: s for s in states if s["ok"]}
        if len(ok) != len(ids):
            return f"no reply from {sorted(set(ids) - set(ok))}"
        now = time.monotonic()
        for i in ids:
            if abs(ok[i]["pos"] - goal[i]) > max_error:
                stall_since[i] = stall_since[i] or now
                if now - stall_since[i] > stall_time:
                    return f"servo {i} is {ok[i]['pos'] - goal[i]:+d} ticks off its goal for {stall_time} s"
            else:
                stall_since[i] = None
        present.update({i: ok[i]["pos"] for i in ids})
        return None

    def hold_here(seconds):
        here = dict(present)
        goal.update(here)
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            step(here, max_speed)
            time.sleep(1 / RATE_HZ)

    first = {i: frames[0]["pos"][str(i)] for i in ids}
    reason = None
    try:
        # Ease to the first frame.
        print("easing to the first frame", flush=True)
        while any(goal[i] != first[i] for i in ids):
            if (reason := step(first, ramp_speed)):
                break
            time.sleep(1 / RATE_HZ)
        # Follow the recording.
        if not reason:
            print(f"playing {len(frames)} frames ({frames[-1]['t']:.1f} s)", flush=True)
            start = time.monotonic()
            for frame in frames:
                time.sleep(max(0.0, start + frame["t"] - time.monotonic()))
                if (reason := step({i: frame["pos"][str(i)] for i in ids}, max_speed)):
                    break
        if reason:
            print("STOPPED:", reason, "- holding where it is", flush=True)
            hold_here(2.0)
        else:
            print(f"done; holding the last frame for {end_hold} s", flush=True)
            hold_here(end_hold)
    except KeyboardInterrupt:
        # Stop sending: the firmware failsafe holds every servo where it is (at a lowered torque limit)
        # instead of letting go mid-motion.
        print("\nCtrl-C: stopped sending; the failsafe is holding. "
              "Support anything that would fall, then run: host_link.py PORT release")
        return
    link.command(seq, torque=False, goals={i: 0 for i in ids})
    print("torque off")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("port")
    parser.add_argument("action", choices=["record", "play"])
    parser.add_argument("file")
    parser.add_argument("--ids", type=lambda s: [int(x) for x in s.split(",")], help="default: every servo found")
    parser.add_argument("--seconds", type=float, default=15)
    parser.add_argument("--countdown", type=int, default=3)
    parser.add_argument("--ramp-speed", type=int, default=400, help="ticks/s while easing to the first frame")
    parser.add_argument("--max-speed", type=int, default=3000, help="ticks/s cap per servo while playing")
    parser.add_argument("--max-error", type=int, default=300, help="ticks off goal that counts as stalled")
    parser.add_argument("--stall-time", type=float, default=0.5)
    parser.add_argument("--end-hold", type=float, default=2.0)
    args = parser.parse_args()
    link = HostLink(args.port)
    time.sleep(0.1)
    link.serial.reset_input_buffer()
    if args.action == "record":
        ids = args.ids or sorted(link.ping()[1])
        record(link, ids, args.file, args.seconds, args.countdown)
    else:
        play(link, args.file, args.ramp_speed, args.max_speed, args.max_error, args.stall_time, args.end_hold)


if __name__ == "__main__":
    main()

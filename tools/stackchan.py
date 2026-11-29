#!/usr/bin/env python3
"""Run a StackChan command over the USB cable, without Muse.

  python tools/stackchan.py mem
  python tools/stackchan.py stackchan.look yaw=30 pitch=20
  python tools/stackchan.py audio.play path=test.opus
  python tools/stackchan.py camera.capture --out photo.jpg
  python tools/stackchan.py stackchan.leds --json '{"red": 0, "green": 80, "blue": 160}'
  python tools/stackchan.py --put cat.jpg pictures/cat.jpg
  python tools/stackchan.py --get pictures/cat.jpg cat.jpg
  python tools/stackchan.py --timeline show.json   # [{"at": 0, "do": "audio.play", ...}, ...]
  python tools/stackchan.py --monitor          # just the device's log

Prints the result's JSON and exits 0 when it's ok. key=value params are
JSON when they parse as JSON (numbers, true, false), strings otherwise.
The port is COM3 unless --port or STACKCHAN_PORT says otherwise; only one
program can have it open, so close a serial monitor first. Needs pyserial,
which esptool brings.
"""

import argparse
import base64
import json
import os
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("needs pyserial: python -m pip install pyserial")


def open_port(name):
    port = serial.Serial()
    port.port = name
    port.baudrate = 115200
    port.timeout = 0.2
    # Raised DTR/RTS reset an ESP32-S3 on its USB port.
    port.dtr = False
    port.rts = False
    port.open()
    return port


def parse_params(pairs, raw):
    params = json.loads(raw) if raw else {}
    for pair in pairs:
        key, sep, value = pair.partition("=")
        if not sep:
            sys.exit(f"params are key=value: {pair}")
        try:
            params[key] = json.loads(value)
        except ValueError:
            params[key] = value
    return params


def monitor(port):
    try:
        while True:
            line = port.readline()
            if line:
                sys.stdout.write(line.decode("utf-8", "replace"))
                sys.stdout.flush()
    except KeyboardInterrupt:
        pass


def run(port, command, params, timeout, show_log):
    request = f"r{int(time.time() * 1000) % 100000000}"
    port.reset_input_buffer()
    port.write(f">sc {request} {command} {json.dumps(params, separators=(',', ':'))}\n".encode())
    prefix = f"@sc {request} ".encode()
    deadline = time.time() + timeout
    while time.time() < deadline:
        line = port.readline()
        if line.startswith(prefix):
            return json.loads(line[len(prefix):])
        if line and show_log:
            sys.stderr.write(line.decode("utf-8", "replace"))
    sys.exit(f"no answer in {timeout:g} s (is the firmware built with STACKCHAN_CONSOLE?)")


# A console line is at most 1 KB: 540 bytes are 720 in base64, with room for the rest.
PUT_PIECE = 540


def put(port, local, card_path, timeout):
    with open(local, "rb") as f:
        data = f.read()
    start = time.time()
    for off in range(0, max(len(data), 1), PUT_PIECE):
        params = {"path": card_path, "data_base64": base64.b64encode(data[off:off + PUT_PIECE]).decode(),
                  "append": off > 0}
        result = run(port, "sd.write", params, timeout, False)
        if not result.get("ok"):
            print(json.dumps(result, ensure_ascii=False, indent=2))
            sys.exit(1)
        sys.stderr.write(f"\r{min(off + PUT_PIECE, len(data))}/{len(data)} bytes")
    sys.stderr.write(f"\rwrote {len(data)} bytes to {card_path} in {time.time() - start:.1f} s\n")


def get(port, card_path, local, timeout):
    data = bytearray()
    while True:
        result = run(port, "sd.read", {"path": card_path, "offset": len(data), "length": 8192}, timeout, False)
        if not result.get("ok"):
            print(json.dumps(result, ensure_ascii=False, indent=2))
            sys.exit(1)
        payload = result["payload"]
        data += base64.b64decode(payload["data_base64"])
        sys.stderr.write(f"\r{len(data)}/{payload['size']} bytes")
        if payload["eof"] or not payload["length"]:
            break
    with open(local, "wb") as f:
        f.write(data)
    sys.stderr.write(f"\rread {len(data)} bytes from {card_path}\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", nargs="?", help="a command such as audio.play, or mem")
    ap.add_argument("params", nargs="*", help="key=value")
    ap.add_argument("--json", help="the params as one JSON object")
    ap.add_argument("--port", default=os.environ.get("STACKCHAN_PORT", "COM3"))
    ap.add_argument("--timeout", type=float, default=30, help="seconds to wait for the answer")
    ap.add_argument("--out", help="camera.capture: save the JPEG here")
    ap.add_argument("--log", action="store_true", help="show the device's log while waiting")
    ap.add_argument("--monitor", action="store_true", help="only show the device's log")
    ap.add_argument("--put", nargs=2, metavar=("LOCAL", "CARD_PATH"), help="copy a file onto the microSD card")
    ap.add_argument("--get", nargs=2, metavar=("CARD_PATH", "LOCAL"), help="copy a file off the microSD card")
    ap.add_argument("--timeline", metavar="LOCAL_JSON",
                    help="copy a timeline to timelines/ on the card and run it at once")
    args = ap.parse_args()

    port = open_port(args.port)
    if args.monitor:
        monitor(port)
        return
    if args.put:
        put(port, *args.put, args.timeout)
        return
    if args.get:
        get(port, *args.get, args.timeout)
        return
    if args.timeline:
        # Over the card: a console line holds 1 KB, a timeline more.
        card_path = "timelines/" + os.path.basename(args.timeline)
        put(port, args.timeline, card_path, args.timeout)
        result = run(port, "timeline.play", {"path": card_path, "start": "now"}, 200, args.log)
        print(json.dumps(result, ensure_ascii=False, indent=2))
        sys.exit(0 if result.get("ok") else 1)
    if not args.command:
        ap.error("a command is required")
    result = run(port, args.command, parse_params(args.params, args.json), args.timeout, args.log)

    payload = result.get("payload") or {}
    if args.out and "data_base64" in payload:
        with open(args.out, "wb") as f:
            f.write(base64.b64decode(payload["data_base64"]))
        payload["data_base64"] = f"(saved to {args.out})"
    elif "data_base64" in payload and len(payload["data_base64"]) > 200:
        payload["data_base64"] = f"({len(payload['data_base64'])} base64 characters; --out saves them)"
    print(json.dumps(result, ensure_ascii=False, indent=2))
    sys.exit(0 if result.get("ok") else 1)


if __name__ == "__main__":
    main()

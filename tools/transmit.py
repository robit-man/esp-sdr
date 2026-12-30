#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Send a bounded raw I/Q waveform or C6 test carrier to ESP-SDR over serial."""

import argparse
import json
from pathlib import Path
import struct
import sys
import time
import zlib


def pack_iq(data, sample_format, limit, alignment):
    """Convert signed interleaved CS8 or CS16LE into the S3's packed IQ10."""
    width, pair, shift = (2, "bb", 2) if sample_format == "cs8" else (4, "<hh", -6)
    count, remainder = divmod(len(data), width)
    if remainder or not count or count > limit or count % alignment:
        raise ValueError(f"I/Q file must contain 1–{limit} pairs in multiples of {alignment}.")
    out = bytearray()
    for i, q in struct.iter_unpack(pair, data):
        if shift > 0:
            i, q = i << shift, q << shift
        else:
            i, q = i >> -shift, q >> -shift
        out.extend(struct.pack("<I", (i & 1023) | ((q & 1023) << 10)))
    return count, out


def bounded_int(low, high):
    def parse(value):
        number = int(value, 10)
        if not low <= number <= high:
            raise argparse.ArgumentTypeError(f"expected an integer between {low} and {high}")
        return number

    return parse


def read_reply(port, expected, timeout=4):
    deadline = time.monotonic() + timeout
    line = bytearray()
    while time.monotonic() < deadline:
        line.extend(port.read_until(b"\n", 256))
        if len(line) > 1024:
            raise ValueError("The device sent an oversized reply.")
        if line.endswith(b"\n"):
            text = line.decode("ascii", errors="replace").strip()
            if text.startswith(expected):
                return text
            if text.startswith("ERR "):
                raise ValueError(text)
            line.clear()
    raise TimeoutError("Timed out waiting for the ESP-SDR reply.")


def command(port, request, expected, timeout=4):
    port.write((request + "\n").encode("ascii"))
    return read_reply(port, expected, timeout)


def open_device(serial, path, baud, expected_mode=None):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        port = serial.Serial(baudrate=baud, timeout=.2, write_timeout=4)
        port.port = path
        port.dtr = port.rts = False
        try:
            port.open()
            mode = command(port, "TXMODE?", "TXMODE ", 1)
            if expected_mode is None or mode == expected_mode:
                return port, mode
        except (serial.SerialException, TimeoutError):
            pass
        except BaseException:
            port.close()
            raise
        port.close()
        time.sleep(.25)
    raise TimeoutError("Could not reconnect to the ESP-SDR serial port.")


def transmit(port, command_line, duration):
    try:
        port.write((command_line + "\n").encode("ascii"))
        return read_reply(port, ("TXDONE", "TXSTOPPED"), duration / 1000 + 4)
    except KeyboardInterrupt:
        port.write(b"\n")
        read_reply(port, ("TXSTOPPED", "TXDONE"))
        raise


def run(args, serial):
    port, mode = open_device(serial, args.port, args.baud)
    if args.operation == "rx":
        with port:
            if mode == "TXMODE TX":
                command(port, "RXMODE", "OK REBOOT")
        return "Receive mode"

    try:
        caps = json.loads(command(port, "TXCAPS", "TXCAPS ")[7:]) if mode == "TXMODE TX" else None
        required = "iq" if args.operation == "iq" else "cw"
        if caps is None:
            available = command(port, "CAPS", "CAPS ").split()
            if ("TXIQ" if required == "iq" else "TXCW") not in available:
                raise ValueError(f"The device does not advertise {required} transmission.")
        elif caps["kind"] != required:
            raise ValueError(f"The device has a {caps['kind']} transmitter.")

        if caps is None or caps["channel"] != args.channel or caps["backoff_qdb"] != args.backoff_qdb:
            command(port, f"TXMODE {args.channel} {args.backoff_qdb}", "OK REBOOT")
            port.close()
            port, mode = open_device(serial, args.port, args.baud, "TXMODE TX")
            caps = json.loads(command(port, "TXCAPS", "TXCAPS ")[7:])

        if args.operation == "tone":
            return transmit(port, f"TXTONE {args.duration_ms}", args.duration_ms)

        if args.rate not in caps["rates_hz"]:
            raise ValueError(f"Sample rate must be one of {caps['rates_hz']}.")
        width = 2 if args.format == "cs8" else 4
        with args.file.open("rb") as samples:
            data = samples.read(caps["max_samples"] * width + 1)
        count, payload = pack_iq(data, args.format, caps["max_samples"], caps["alignment"])
        command(port, f"TXRATE {args.rate}", "OK")
        command(port, f"TXLOAD {count} {zlib.crc32(payload)}", "TXREADY")
        port.write(payload)
        read_reply(port, "OK")
        return transmit(port, f"TXPLAY {args.duration_ms}", args.duration_ms)
    finally:
        try:
            if mode == "TXMODE TX" and port.is_open:
                command(port, "RXMODE", "OK REBOOT")
        finally:
            port.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="native USB serial device or UART adapter")
    parser.add_argument("--baud", type=int, default=2000000)
    commands = parser.add_subparsers(dest="operation", required=True)
    for name in ("iq", "tone"):
        command_parser = commands.add_parser(name)
        command_parser.add_argument("--channel", type=bounded_int(1, 13), metavar="1–13", required=True)
        command_parser.add_argument("--backoff-qdb", type=bounded_int(0, 120), metavar="0–120", required=True)
        command_parser.add_argument("--duration-ms", type=bounded_int(1, 60000), metavar="1–60000", required=True)
        if name == "iq":
            command_parser.add_argument("file", type=Path)
            command_parser.add_argument("--format", choices=("cs8", "cs16le"), default="cs16le")
            command_parser.add_argument("--rate", type=int, required=True)
    commands.add_parser("rx", help="return the board to receive mode")
    args = parser.parse_args()
    try:
        import serial
    except ImportError:
        parser.exit(1, "Install pyserial to use the transmit tool.\n")
    try:
        print(run(args, serial))
    except KeyboardInterrupt:
        return 130
    except (OSError, ValueError, TimeoutError) as error:
        print(f"ESP-SDR: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

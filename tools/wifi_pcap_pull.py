#!/usr/bin/env python3
"""Turn a NinjaWatch 'PCAP DUMP' into a .pcap file you can open in Wireshark.

NinjaWatch captures the Wi-Fi frames its sniffer already hears (it transmits
nothing) into a buffer in memory, then streams that buffer over USB as base64
between '=== PCAP BEGIN ===' and '=== PCAP END ==='. This script reads that
stream and writes the raw bytes back out as a .pcap (link type 105, raw
802.11).

Usage, with the watch on USB:
    # capture a session on the watch first:
    #   open its USB serial console and send:  PCAP ON
    #   let it run, then:                       PCAP DUMP
    # while it dumps, read the port here:
    python3 wifi_pcap_pull.py --port /dev/ttyACM0 -o capture.pcap

Or paste/redirect a saved console log instead of reading the port live:
    python3 wifi_pcap_pull.py --in console.txt -o capture.pcap
    python3 wifi_pcap_pull.py < console.txt > capture.pcap
"""
import argparse
import base64
import sys

BEGIN = "=== PCAP BEGIN ==="
END = "=== PCAP END"


def lines_from_port(port, baud, idle_limit):
    try:
        import serial  # pyserial
    except ImportError:
        sys.exit("pyserial is needed for --port: pip install pyserial")
    import time
    with serial.Serial(port, baud, timeout=1) as s:
        started = False
        last = time.time()
        buf = b""
        while True:
            chunk = s.read(4096)
            if chunk:
                last = time.time()
                buf += chunk
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    text = line.decode("ascii", "replace").strip()
                    if BEGIN in text:
                        started = True
                    yield text
                    if text.startswith(END):
                        return
            elif time.time() - last > idle_limit:
                if started:
                    return
                sys.stderr.write(
                    "No dump seen yet. On the watch's console send 'PCAP DUMP'.\n")
                last = time.time()


def lines_from_file(f):
    for raw in f:
        yield raw.rstrip("\n")


def collect(lines):
    """Pull the base64 body out from between the markers; return raw bytes."""
    body = []
    inside = False
    saw_end = False
    for text in lines:
        if BEGIN in text:
            inside = True
            body = []
            continue
        if text.startswith(END):
            saw_end = True
            break
        if inside and text:
            body.append(text)
    if not inside and not body:
        sys.exit("No '%s' marker found. Did the watch dump a capture?" % BEGIN)
    if not saw_end:
        sys.stderr.write("Warning: no END marker; the dump may be cut short.\n")
    try:
        return base64.b64decode("".join(body))
    except Exception as e:
        sys.exit("Could not decode the dump: %s" % e)


def main():
    ap = argparse.ArgumentParser(description="NinjaWatch Wi-Fi PCAP puller")
    ap.add_argument("--port", help="serial port, e.g. /dev/ttyACM0 or COM5")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--idle", type=float, default=5.0,
                    help="seconds of silence after which reading stops")
    ap.add_argument("--in", dest="infile",
                    help="read a saved console log instead of a port")
    ap.add_argument("-o", "--out", default="-",
                    help="output .pcap (default: stdout)")
    a = ap.parse_args()

    if a.port:
        lines = lines_from_port(a.port, a.baud, a.idle)
    elif a.infile:
        with open(a.infile, "r", errors="replace") as f:
            lines = list(lines_from_file(f))
    else:
        lines = list(lines_from_file(sys.stdin))

    data = collect(lines)
    if len(data) < 24:
        sys.exit("The capture is empty (no frames). Run 'PCAP ON', let it "
                 "catch some traffic, then 'PCAP DUMP'.")

    if a.out == "-":
        sys.stdout.buffer.write(data)
    else:
        with open(a.out, "wb") as f:
            f.write(data)
        # 24-byte global header, then 16-byte record headers.
        frames = "some"
        sys.stderr.write("Wrote %s (%d bytes). Open it in Wireshark.\n"
                         % (a.out, len(data)))


if __name__ == "__main__":
    main()

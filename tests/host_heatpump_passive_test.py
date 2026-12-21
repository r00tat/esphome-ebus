#!/usr/bin/env python3
"""Host integration test for passive monitoring in the vaillant_heatpump component.

Runs the compiled host-platform firmware (examples/host-heatpump-passive-test.yaml,
listen-only hub) and plays a bus on the PTY: AUTO-SYN every ~40 ms and, between
the SYNs, complete foreign exchanges as they were captured on a real
installation (VRC 720 regulator 0x10, myVaillant gateway 0xF1, HMU 0x08 with its
outdoor unit 0xE0, hydraulic tower 0x76):

- B511 `01` status records from the regulator to the HMU and to the tower,
  shared by several entities, the tower one selected by `address: 0x76`;
- a B509 selector and a B51A selector read by the gateway;
- B510 `00` SetMode (values in the request) and B521 `00` OMUControl (values
  in the response), decoded as bus records;
- B516 energy totals the gateway reads from the HMU (vaillant_energy),
  including a "no value" reply and a source byte that must not match;
- a foreign request to an unrelated selector, which must not be attributed.

The firmware log is asserted for the published entity states, and the wire
for silence: a listen-only hub must not send a single byte.

Usage: uv run python tests/host_heatpump_passive_test.py [path-to-host-binary]
Exit code 0 = pass, 1 = fail.
"""

import os
import pty
import select
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from host_test import (
    ACK,
    ANSI_RE,
    F32,
    PTY_LINK,
    REPO_ROOT,
    SYN,
    build_response,
    build_telegram,
)

DEFAULT_BINARY = (
    REPO_ROOT
    / "examples/.esphome/build/heatpump-passive-test/.pioenvs/heatpump-passive-test/program"
)


def exchange(src, dst, sb, request, response):
    """Request telegram, slave ACK, response, master ACK (PB 0xB5)."""
    return (
        build_telegram(src, dst, 0xB5, sb, request)
        + bytes([ACK])
        + build_response(response)
        + bytes([ACK])
    )


EXCHANGES = [
    # Regulator -> HMU B511 01: flow 40.0, return 35.0, outdoor 5.5, DHW 50.0,
    # storage (no value), pump on.
    exchange(0x10, 0x08, 0x11, bytes([0x01]), bytes([0x50, 0x46, 0x80, 0x05, 0x64, 0xFF, 0x01])),
    # Regulator -> tower B511 01, as captured: flow (no value), return 24.5.
    exchange(0x10, 0x76, 0x11, bytes([0x01]), bytes.fromhex("ff310009ff5c0000ff")),
    # Gateway -> HMU B509 FC 08: flow temperature 31.5 (float).
    exchange(0xF1, 0x08, 0x09, bytes([0x54, 0x02, 0x00, 0xFC, 0x08]),
             bytes([0x02, 0x01, 0xFC, 0x08]) + F32(31.5)),
    # Gateway -> HMU B51A 05 FF 32 24: current consumed power 1.9 kW, as captured.
    exchange(0xF1, 0x08, 0x1A, bytes([0x05, 0xFF, 0x32, 0x24]), bytes.fromhex("ff083513000000000000")),
    # Regulator -> HMU B510 00 SetMode, as captured: auto, flow 25.0, DHW no value.
    exchange(0x10, 0x08, 0x10, bytes.fromhex("000032ffffff060000"), bytes([0x01])),
    # HMU -> outdoor unit B521 00, as captured: requested prerun; state prerun,
    # last fan_overrun, brine outlet 4.0, air inlet 8.375, fan 340 rpm, 40 %.
    exchange(0x03, 0xE0, 0x21, bytes.fromhex("00012128e4ffff4600"),
             bytes.fromhex("0106400086000722282500")),
    # Gateway -> HMU B516 energy totals, as captured: electrical heating
    # 19190 kWh, environmental heating 44287 kWh, fuel heating "no value".
    exchange(0xF1, 0x08, 0x16, bytes.fromhex("1000ffff83030000"), bytes.fromhex("000000830395357868924b")),
    exchange(0xF1, 0x08, 0x16, bytes.fromhex("1000ffff42030000"), bytes.fromhex("0000014203953506f1284c")),
    exchange(0xF1, 0x08, 0x16, bytes.fromhex("1000ffff84030000"), bytes.fromhex("1000ff8403953500000000")),
    # Unrelated gateway read (B509 18 0B): no entity subscribes, nothing may
    # be published from it.
    exchange(0xF1, 0x08, 0x09, bytes([0x54, 0x02, 0x00, 0x18, 0x0B]), bytes.fromhex("0201180b6a07")),
]

EXPECTED_LOG_LINES = [
    "'Status Flow Temperature' >> 40.0 °C",
    "'Status Return Temperature' >> 35.0 °C",
    "'Tower Status Return Temperature' >> 24.5 °C",
    "'Pump State' >> 'on'",
    "'Flow Temperature' >> 31.5 °C",
    "'Current Consumed Power' >> 1.9 kW",
    "'Requested Flow Temperature' >> 25.0 °C",
    "'Requested Heating Mode' >> 'auto'",
    "'Outdoor Unit Requested State' >> 'prerun'",
    "'Outdoor Unit State' >> 'prerun'",
    "'Outdoor Unit Brine Outlet Temperature' >> 4.0 °C",
    "'Outdoor Unit Air Inlet Temperature' >> 8.4 °C",
    "'Outdoor Unit Fan Speed' >> 340 rpm",
    "'Outdoor Unit Fan Power' >> 40 %",
    "'Electrical Heating Total' >> 19190.00 kWh",
    "'Environmental Heating Total' >> 44287.00 kWh",
    "'Fuel Heating Total' >> nan kWh",
]

# The HMU status must never leak into the tower entity and vice versa.
FORBIDDEN_LOG_LINES = [
    # Source byte 0x03 is not 0x83: the gateway's totals must not leak into it.
    "'Nibble Electrical Heating Total' >>",
    "'Tower Status Return Temperature' >> 35.0 °C",
    "'Status Return Temperature' >> 24.5 °C",
]


def main():
    binary = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_BINARY
    if not binary.exists():
        print(f"FAIL: host binary not found: {binary}")
        print("Build it first: esphome compile examples/host-heatpump-passive-test.yaml")
        return 1

    master_fd, slave_fd = pty.openpty()
    slave_name = os.ttyname(slave_fd)
    if os.path.lexists(PTY_LINK):
        os.remove(PTY_LINK)
    os.symlink(slave_name, PTY_LINK)

    failures = []
    proc = None
    hub_bytes = bytearray()
    try:
        log_file = tempfile.NamedTemporaryFile(
            mode="w+b", prefix="heatpump-passive-test-", suffix=".log", delete=False
        )
        log_path = log_file.name
        proc = subprocess.Popen(
            [str(binary)], stdout=log_file, stderr=subprocess.STDOUT, cwd=str(REPO_ROOT)
        )
        # The firmware does not read the UART while it boots; give it a moment
        # so the first exchanges do not pile up in the PTY buffer.
        time.sleep(2.0)

        t0 = time.monotonic()
        next_syn = t0
        next_exchange = t0 + 0.2
        index = 0
        rounds = 0
        while time.monotonic() - t0 < 12.0 and rounds < 3:
            now = time.monotonic()
            if now >= next_exchange:
                os.write(master_fd, EXCHANGES[index])
                index += 1
                if index == len(EXCHANGES):
                    index = 0
                    rounds += 1
                next_exchange = now + 0.4
                next_syn = now + 0.15  # a telegram takes ~100 ms at 2400 baud
            elif now >= next_syn:
                os.write(master_fd, bytes([SYN]))
                next_syn = now + 0.040
            r, _, _ = select.select([master_fd], [], [], 0.01)
            if r:
                try:
                    hub_bytes += os.read(master_fd, 4096)
                except OSError:
                    break
        time.sleep(1.0)

        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        log_file.close()

        # ---- wire-side assertion: listen-only means silent ----
        if hub_bytes:
            failures.append(f"listen-only hub transmitted {len(hub_bytes)} bytes: {hub_bytes[:32].hex(' ')}")
        print(f"wire: {rounds} rounds of {len(EXCHANGES)} foreign exchanges, hub sent {len(hub_bytes)} bytes")

        # ---- log-side assertions ----
        with open(log_path, "rb") as f:
            log = ANSI_RE.sub("", f.read().decode("utf-8", errors="replace"))
        for line in EXPECTED_LOG_LINES:
            if line not in log:
                failures.append(f"log line missing: {line!r}")
        for line in FORBIDDEN_LOG_LINES:
            if line in log:
                failures.append(f"log line must not appear: {line!r}")

        if failures:
            print(f"\nFAIL ({len(failures)} problem(s)):")
            for f_ in failures:
                print(f"  - {f_}")
            print(f"\n--- firmware log ({log_path}) tail ---")
            print("\n".join(log.splitlines()[-40:]))
            return 1
        print("PASS: vaillant_heatpump passive monitoring host test")
        print(f"(firmware log kept at {log_path})")
        return 0
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master_fd)
        os.close(slave_fd)
        if os.path.lexists(PTY_LINK):
            os.remove(PTY_LINK)


if __name__ == "__main__":
    sys.exit(main())

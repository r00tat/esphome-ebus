#!/usr/bin/env python3
"""Host integration test for the vaillant_heatpump component.

Runs the compiled host-platform firmware (examples/host-heatpump-test.yaml)
against the PTY eBUS simulator of tests/host_test.py, extended with canned
heat-pump replies:

- B509 register selectors (`54 02 00 REG TYPE`), float and padded word;
- B51A statistics selectors (`05 IDX GROUP REG`), D2C values and the
  `<IDX> 01` "no value" form;
- B511 fixed-layout records (status `01`, state `07`, compressor statistics
  `18 01`), several entities sharing one telegram;
- the B503 `00 01` current-error list.

The firmware log is asserted for the published entity states, and the wire
for request sharing: the three B511 01 entities must cost one telegram per
poll cycle.

Usage: uv run python tests/host_heatpump_test.py [path-to-host-binary]
Exit code 0 = pass, 1 = fail.
"""

import os
import pty
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from host_test import ANSI_RE, F32, PTY_LINK, REPO_ROOT, U16, Simulator, build_response

DEFAULT_BINARY = (
    REPO_ROOT / "examples/.esphome/build/heatpump-host-test/.pioenvs/heatpump-host-test/program"
)

# (SB, request payload) -> reply payload (the logical bytes after the length).
HEATPUMP_REPLIES = {
    # B509 `54 02 00 FC 08` -> `02 01 FC 08 <f32>`: flow temperature.
    (0x09, bytes([0x54, 0x02, 0x00, 0xFC, 0x08])): bytes([0x02, 0x01, 0xFC, 0x08]) + F32(35.25),
    # B509 `C3 0B`: compressor starts, word + two zero padding bytes.
    (0x09, bytes([0x54, 0x02, 0x00, 0xC3, 0x0B])): bytes([0x02, 0x01, 0xC3, 0x0B]) + U16(4605) + bytes(2),
    # B51A `05 FF 32 22` -> `FF 08 <class> <D2C>`: source inlet -3.5 C.
    (0x1A, bytes([0x05, 0xFF, 0x32, 0x22])): bytes([0xFF, 0x08, 0x38, 0xC8, 0xFF]) + bytes(5),
    # B51A `05 FF 32 25`: the ebusd example reply, 22.4 % utilization.
    (0x1A, bytes([0x05, 0xFF, 0x32, 0x25])): bytes.fromhex("ff083867010000000000"),
    # B51A `05 FF 32 3E`: "no value" form (air-source unit, no brine circuit).
    (0x1A, bytes([0x05, 0xFF, 0x32, 0x3E])): bytes([0xFF, 0x01]),
    # B51A `05 8F 35 34`: heating mode active = yes.
    (0x1A, bytes([0x05, 0x8F, 0x35, 0x34])): bytes([0x8F, 0x08, 0x01, 0x01]) + bytes(6),
    # B511 `01`: D1C flow 40.0, D1C return 35.0, D2B outdoor 5.5, D1C DHW 50.0,
    # D1C storage (no value), pump state on.
    (0x11, bytes([0x01])): bytes([0x50, 0x46, 0x80, 0x05, 0x64, 0xFF, 0x01]),
    # B511 `07`: state record, state byte 0x09 = heating.
    (0x11, bytes([0x07])): bytes([0x00, 0x00, 0x00, 0x01, 0x09]),
    # B511 `18 01`: IGN, runtime 123456 min, 4321 starts.
    (0x11, bytes([0x18, 0x01])): bytes([0x00]) + struct.pack("<II", 123456, 4321),
    # B503 `00 01`: current errors 70 and 22, three empty slots.
    (0x03, bytes([0x00, 0x01])): U16(70) + U16(0xFFFF) + U16(22) + U16(0xFFFF) + U16(0xFFFF),
}

EXPECTED_LOG_LINES = [
    "'Flow Temperature' >> 35.2 °C",
    "'Compressor Start Count' >> 4605",
    "'Source Inlet Temperature' >> -3.5 °C",
    "'Compressor Utilization' >> 22 %",
    "'Source Circuit Pressure' >> nan bar",
    "'Heating Mode Active' >> ON",
    "'Status Flow Temperature' >> 40.0 °C",
    "'Status Outdoor Temperature' >> 5.5 °C",
    "'Compressor Runtime Heating' >> 123456 min",
    "'Pump State' >> 'on'",
    "'Heat Pump State' >> 'heating'",
    "'Current Errors' >> '70, 22'",
]


class HeatPumpSimulator(Simulator):
    """The shared simulator, answering the heat-pump selectors as well."""

    def __init__(self, fd):
        super().__init__(fd)
        self.heatpump_counts = {}  # (sb, request payload) -> answers

    def build_response_for(self, pb, sb, data):
        key = (sb, bytes(data))
        if pb == 0xB5 and key in HEATPUMP_REPLIES:
            self.heatpump_counts[key] = self.heatpump_counts.get(key, 0) + 1
            return build_response(HEATPUMP_REPLIES[key])
        return super().build_response_for(pb, sb, data)


def wire_done(sim):
    return all(sim.heatpump_counts.get(key, 0) >= 2 for key in HEATPUMP_REPLIES)


def main():
    binary = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_BINARY
    if not binary.exists():
        print(f"FAIL: host binary not found: {binary}")
        print("Build it first: esphome compile examples/host-heatpump-test.yaml")
        return 1

    master_fd, slave_fd = pty.openpty()
    slave_name = os.ttyname(slave_fd)
    if os.path.lexists(PTY_LINK):
        os.remove(PTY_LINK)
    os.symlink(slave_name, PTY_LINK)

    failures = []
    proc = None
    try:
        log_file = tempfile.NamedTemporaryFile(
            mode="w+b", prefix="heatpump-host-test-", suffix=".log", delete=False
        )
        log_path = log_file.name
        proc = subprocess.Popen(
            [str(binary)], stdout=log_file, stderr=subprocess.STDOUT, cwd=str(REPO_ROOT)
        )

        sim = HeatPumpSimulator(master_fd)
        # Two poll cycles at 5 s; 45 s is the hard timeout.
        sim.run(timeout_s=45.0, min_elapsed_s=10.0, done_cb=lambda: wire_done(sim))
        sim.stop = True

        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        log_file.close()

        # ---- wire-side assertions ----
        if sim.errors:
            failures.append(f"simulator errors: {sim.errors[:10]}")
        for key, _ in HEATPUMP_REPLIES.items():
            count = sim.heatpump_counts.get(key, 0)
            if count < 2:
                failures.append(
                    f"selector SB={key[0]:02X} {key[1].hex()} answered {count} times, expected >= 2"
                )
        # Request sharing: three entities read B511 01, one reads B511 07, so
        # both records must be requested equally often.
        n_status01 = sim.heatpump_counts.get((0x11, bytes([0x01])), 0)
        n_state = sim.heatpump_counts.get((0x11, bytes([0x07])), 0)
        if abs(n_status01 - n_state) > 1:
            failures.append(
                f"B511 01 requested {n_status01} times vs B511 07 {n_state} times; "
                "entities reading the same telegram must share one query"
            )
        print(f"wire: {len(sim.requests)} requests, "
              f"{sum(sim.heatpump_counts.values())} heat-pump answers "
              f"(B511 01: {n_status01}, B511 07: {n_state})")

        # ---- log-side assertions ----
        with open(log_path, "rb") as f:
            log = ANSI_RE.sub("", f.read().decode("utf-8", errors="replace"))
        for line in EXPECTED_LOG_LINES:
            if line not in log:
                failures.append(f"log line missing: {line!r}")

        if failures:
            print(f"\nFAIL ({len(failures)} problem(s)):")
            for f_ in failures:
                print(f"  - {f_}")
            print(f"\n--- firmware log ({log_path}) tail ---")
            print("\n".join(log.splitlines()[-40:]))
            return 1
        print("PASS: vaillant_heatpump host integration test")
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

#!/usr/bin/env python3
from __future__ import annotations

from pathlib import Path
import struct
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import glsd301p_link_decode as decoder  # noqa: E402


def joined_vector() -> bytes:
    """Same state as test_diag_layout()'s joined case in the C test."""
    raw = bytearray(64)
    raw[0] = 1
    raw[1] = 0xC7
    struct.pack_into("<3H", raw, 2, 0x0000, 0xFFFF, 0xFFFF)
    struct.pack_into("<8I", raw, 8, 0x01020304, 1500, 3000, 0, 0, 0, 0, 0)
    struct.pack_into("<8H", raw, 40, 0, 2, 3, 4, 5, 6, 7, 0x0000)
    raw[56:60] = bytes([1, 0x05, 0x99, 0x80])
    struct.pack_into("<2H", raw, 60, 0xFFFF, 12)
    return bytes(raw)


class LinkDecodeTests(unittest.TestCase):
    def test_joined_vector(self) -> None:
        d = decoder.decode_link_snapshot(joined_vector())
        self.assertEqual(d["version"], 1)
        self.assertTrue(d["flags"]["joined"])
        self.assertTrue(d["flags"]["parent_valid"])
        self.assertTrue(d["flags"]["keepalive_verified"])
        self.assertFalse(d["flags"]["alternate_parent"])
        self.assertEqual(d["parent"], 0x0000)
        self.assertIsNone(d["previous_parent"])
        self.assertEqual(d["uptime_ms"], 0x01020304)
        self.assertEqual(d["keepalive_ack_age_ms"], 1500)
        self.assertEqual(d["keepalive_failures"], 0)
        self.assertEqual(d["parent_age_ms"], 3000)
        self.assertEqual(d["report_restore_failures"], 2)
        lvl = d["level"]
        self.assertEqual((lvl["move"], lvl["step"], lvl["move_to_level"],
                          lvl["stop"], lvl["dup_suppressed"]), (3, 4, 5, 6, 7))
        self.assertEqual(lvl["last_src_addr"], 0x0000)
        self.assertEqual((lvl["last_src_ep"], lvl["last_cmd_id"],
                          lvl["last_tsn"]), (1, 5, 0x99))
        self.assertEqual(lvl["max_interp_gap_ms"], 0xFFFF)
        self.assertEqual(lvl["max_cmd_to_output_ms"], 12)
        self.assertEqual(d["brightness"], 0x80)

    def test_no_ack_since_boot(self) -> None:
        raw = bytearray(joined_vector())
        struct.pack_into("<I", raw, 12, 0xFFFFFFFF)
        self.assertIsNone(decoder.decode_link_snapshot(bytes(raw))["keepalive_ack_age_ms"])

    def test_parent_hidden_unless_valid(self) -> None:
        raw = bytearray(joined_vector())
        raw[1] &= 0x7F
        self.assertIsNone(decoder.decode_link_snapshot(bytes(raw))["parent"])

    def test_rejects_bad_length_and_version(self) -> None:
        with self.assertRaises(decoder.LinkDecodeError):
            decoder.decode_link_snapshot(joined_vector()[:63])
        with self.assertRaises(decoder.LinkDecodeError):
            decoder.decode_link_snapshot(joined_vector() + b"\x00")
        raw = bytearray(joined_vector())
        raw[0] = 2
        with self.assertRaises(decoder.LinkDecodeError):
            decoder.decode_link_snapshot(bytes(raw))

    def test_cli(self) -> None:
        ok = subprocess.run(
            [sys.executable, str(TOOLS / "glsd301p_link_decode.py"),
             joined_vector().hex()],
            capture_output=True, text=True)
        self.assertEqual(ok.returncode, 0, ok.stderr)
        self.assertIn('"keepalive_ack_age_ms": 1500', ok.stdout)
        bad = subprocess.run(
            [sys.executable, str(TOOLS / "glsd301p_link_decode.py"), "00"],
            capture_output=True, text=True)
        self.assertEqual(bad.returncode, 2)


if __name__ == "__main__":
    unittest.main()

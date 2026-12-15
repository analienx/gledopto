#!/usr/bin/env python3
"""Decode GL-SD-301P ED-010 link/dimming snapshots (Basic 0xFF12, v1, 64 B LE).

Layout (offset, type, meaning) -- src/glsd301p_link_diagnostics.h:
    0  u8   version (1)
    1  u8   flags (bit 0 joined, 1 RX-on-idle, 2 keepalive verified,
                3 alternate-parent rejoin active, 4 recovery active,
                5 OTA active, 6 reporting initialised, 7 parent valid)
    2  u16  parent short address; 0xFFFF unknown (0x0000 is valid)
    4  u16  previous parent
    6  u16  last lost parent
    8  u32  uptime ms, modulo uint32
   12  u32  ms since the parent last acknowledged a keepalive poll;
            0xFFFFFFFF none since boot
   16  u32  current parent age ms (0 while not joined)
   20  u32  last recovery duration ms
   24  u32  longest recovery duration ms
   28  u32  loss episodes
   32  u32  parent changes
   36  u32  same-parent rejoins
   40  u16  keepalive poll failures (refused, not acknowledged, or no
            confirm within 10 s)
   42  u16  reporting-table restore failures
   44  u16  accepted Move / 46 Step / 48 MoveToLevel commands
   50  u16  Stop commands
   52  u16  suppressed duplicate Level commands
   54  u16  last Level command source NWK address (0xFFFF none)
   56  u8   last Level source endpoint / 57 command id / 58 ZCL TSN
   59  u8   current brightness (CurrentLevel)
   60  u16  longest interpolation tick gap ms, saturated
   62  u16  longest command-to-output delay ms, saturated

Read 0xFF12 on its own: together with 0xFF10 the read response does not
fit one Zigbee frame.
"""
from __future__ import annotations

import argparse
import json
import struct
import sys

LINK_SIZE = 64
LINK_VERSION = 1
ADDR_UNKNOWN = 0xFFFF

FLAG_NAMES = (
    "joined",
    "rx_on_idle",
    "keepalive_verified",
    "alternate_parent",
    "recovery_active",
    "ota_active",
    "reporting_init",
    "parent_valid",
)


class LinkDecodeError(ValueError):
    pass


def _addr(value: int) -> int | None:
    return None if value == ADDR_UNKNOWN else value


def decode_link_snapshot(data: bytes) -> dict:
    if len(data) != LINK_SIZE:
        raise LinkDecodeError(
            f"link snapshot must be {LINK_SIZE} bytes, got {len(data)}")
    if data[0] != LINK_VERSION:
        raise LinkDecodeError(
            f"unsupported link version {data[0]}, want {LINK_VERSION}")
    flags_raw = data[1]
    parent, prev, lost = struct.unpack_from("<3H", data, 2)
    (uptime, ack_age, parent_age, last_rec, max_rec, losses, changes,
     same) = struct.unpack_from("<8I", data, 8)
    (poll_fail, restore_fail, move, step, mtl, stop, dup,
     src) = struct.unpack_from("<8H", data, 40)
    gap, cmd_out = struct.unpack_from("<2H", data, 60)
    flags = {name: bool(flags_raw & (1 << bit))
             for bit, name in enumerate(FLAG_NAMES)}
    return {
        "version": data[0],
        "flags": flags,
        "flags_raw": flags_raw,
        "parent": _addr(parent) if flags["parent_valid"] else None,
        "previous_parent": _addr(prev),
        "last_lost_parent": _addr(lost),
        "uptime_ms": uptime,
        "keepalive_ack_age_ms": None if ack_age == 0xFFFFFFFF else ack_age,
        "parent_age_ms": parent_age,
        "last_recovery_ms": last_rec,
        "max_recovery_ms": max_rec,
        "loss_episodes": losses,
        "parent_changes": changes,
        "same_parent_rejoins": same,
        "keepalive_failures": poll_fail,
        "report_restore_failures": restore_fail,
        "level": {
            "move": move,
            "step": step,
            "move_to_level": mtl,
            "stop": stop,
            "dup_suppressed": dup,
            "last_src_addr": _addr(src),
            "last_src_ep": data[56],
            "last_cmd_id": data[57],
            "last_tsn": data[58],
            "max_interp_gap_ms": gap,
            "max_cmd_to_output_ms": cmd_out,
        },
        "brightness": data[59],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Decode a GL-SD-301P v1 link snapshot (Basic 0xFF12).")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("hex", nargs="?", help="64-byte snapshot as hex")
    group.add_argument("--binary-file", metavar="PATH",
                       help="read the 64 raw bytes from a file")
    args = parser.parse_args(argv)
    try:
        if args.binary_file:
            with open(args.binary_file, "rb") as fh:
                raw = fh.read()
        else:
            raw = bytes.fromhex(args.hex)
        decoded = decode_link_snapshot(raw)
    except (ValueError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    print(json.dumps(decoded, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())

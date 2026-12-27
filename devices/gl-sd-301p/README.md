# GL-SD-301P — device ledger

GLEDOPTO GL-SD-301P Zigbee triac AC dimmer, mains powered.

## Production unit

```text
friendly_name     LivingRoomCircleLightDimmer
IEEE              0xa4c13850cfcdb3a4
model             GL-SD-301P
manufacturer      GLEDOPTO
softwareBuildID   20651203
dateCode          20240704
stock role        Router
endpoint          11 (0x0B)
track             PRODUCTION_ONLY_NO_SPARE
```

## Established architecture

| Fact | State |
|---|---|
| Zigbee MCU family | Telink TC32/B85, TLSR8258 family |
| Flash class | 512 KiB |
| POWER_STAGE_CONTROL | **SECOND_MCU_UART** |
| Power-stage UART | **9600 8N1, PB1 TX / PA0 RX** |
| Normal control frame | **A5 5A 01 VV 04 AA** |
| Confirmed electrical OFF | **A5 5A 01 00 04 AA** |
| Physical PUSH input | **PC2** |
| Auxiliary compatibility input | **PB4** |
| Flash safe-voltage/VBAT ADC pin | **PB3** |
| OTA client | Present/reachable on stock lineage |
| Endpoint | 11 |
| Existing stock binds | genOnOff + genLevelCtrl → coordinator-side target recorded in evidence |

## Working End Device firmware: ED-009 (live since 2026-11-14)

```text
softwareBuildID    GLSD-ED-009
fileVersion        0x7F0A0001
role               EndDevice (RX on when idle), endpoint 11
source             PR #12: firmware reviewed at 20123fe; OTA published by CI run 43583914672 at 15ffb75
OTA SHA-256        d93ed2f8d091dbca2f607da2d418767050f9fb0236fca5f5cf3e4629a63e3fd9
OTA SHA-512        b37c5c523d00fba8b45968e15bdc8adbd5fdede64912ca08fe5e8324af6486272554302e3ebeea979b6935f0029bc548d801da3e7fb24f6a0cefb3066c4f76d8
inner .bin SHA-256 07686fb96fe5bde0043cb4c4fb41219f83317552fc02756cc92c9b7b2887b4be
installed          2026-11-14 by OTA from GLSD-ED-008 (1526 s, 2883 x 50-byte blocks, single attempt)
post-OTA bench     fresh build PASS, fresh file version PASS, converter PASS, supply PASS
PB3 supply         first reading after boot 3272 mV, 0 refused saves
owner acceptance   in daily use: "works as charm"
```

Not proven yet: the bench `startup` power-cycle cases, stock-to-custom
conversion by OTA (this unit was first converted by SWire) and vendor
recovery by OTA. The repository README explains how to reuse it on another
GL-SD-301P.

## ED-011 candidate (in review, not installed)

`GLSD-ED-011`, file version `0x7F0C0001` (APP_BUILD `0x0C`), uses the same
attributes and reporting as ED-010. See `STATUS.md` for its two fixes.

Use `tools/glsd301p_release_plan.py --upgrade-from-ed010` with the reviewed
ED-011 OTA and quarantine sidecar from [run 52080709072](https://github.com/analienx/gledopto/actions/runs/52080709072).
Supply the installed ED-010 OTA from [run 49498142915](https://github.com/analienx/gledopto/actions/runs/49498142915)
with `--rollback-image`, plus distinct direct OTA URLs via `--url` and
`--rollback-url`. The planner checks both images against their pinned hashes
and writes an inert plan to `--out`. Before a live update, confirm the
running ED-010 build and file version and verify both served images by SHA-512.
Rollback over Zigbee requires a reachable device.

## ED-010 (installed on the reference lamp)

```text
softwareBuildID    GLSD-ED-010
fileVersion        0x7F0B0001 (APP_BUILD 0x0B)
dateCode           UTC date of the built commit
Basic 0xFF10/0xFF11 unchanged (48 B health, 10 B supply)
Basic 0xFF12       v1 64-byte read-only link/dimming snapshot; read it alone
```

Changes against ED-009:

- Keepalive: one MAC data poll (`zb_endDeviceSyncReq`) after every join and
  every 60 s. The pinned `libzb_ed.a` refuses any poll rate on an RX-on device
  (`zdo_set_pollRate` returns `ZDO_NOT_SUPPORTED`), so `zb_setPollRate` is
  banned by the build. A refused poll, a missing parent ACK or no confirm
  within 10 s retries after 5, 15 and 60 s. Independently, the SDK counts a
  poll's MAC NO_ACK, like a failed unicast to the parent, toward its own
  parent-loss rejoin after 5 in a row; an acknowledged poll resets the count.
  Suspended during rejoin and OTA. No MQTT traffic.
- Adaptive rejoin parent: after 2 losses of the same parent or 3 of any parent
  within 10 minutes, the next rejoin does not prefer the previous parent. Built
  in only because the pinned `libzb_ed.a` (`nwk_join.o`) reads
  `PRE_PARENT_FIRST_WHEN_REJOIN`; the build log records `ADAPTIVE_PARENT`.
  It does not avoid that parent: the SDK then takes the strongest candidate,
  which may be the same router. Repeated failures inside one outage count
  as one loss.
- Dimming: 40 ms interpolation, fractional Move rates, replace and Stop
  advance to "now" first, Stop reports the frozen level, exact duplicates of
  the last 8 Level commands within 350 ms are dropped (Stop and direction
  changes never).
- Reporting: the SDK table is restored through pinned patch P8, which rejects
  failed reads, counts above 8, a profile other than Home Automation, bad
  intervals, duplicates, unknown or non-reportable attributes; a bad table
  starts clean. Defaults (OnOff 0/600 s, Level 1/600 s/1) fill only missing
  entries and live in RAM; only a coordinator's Configure Reporting is saved.
  Serviced once a second; after every (re)join the current state is
  reported again, since reports fired while unjoined are lost.

Bench phases for it: `link`, `link-soak`, `reporting`, `dimming` and
`comparison` in `tools/glsd301p_bench.py`. Installing it needs a separate
owner approval for the exact artifact: the OTA from the PR-head CI run, named
by commit SHA. The dateCode follows the commit date, so a rebased or squashed
commit builds different bytes and needs its own CI artifact.

Upgrade index: as for ED-009, one entry with min/max fileVersion = the
installed ED-009 `0x7F0A0001` and no hardwareVersion keys (the Telink query
carries none). `glsd301p_final_preflight.py` models only the stock-to-custom
conversion and does not apply to this upgrade; plan it with
`glsd301p_release_plan.py --upgrade-from-ed009` (no preflight, the ED-009
rollback below is required).

Rollback: the ED-009 OTA above (SHA-256 `d93ed2f8…3e3fd9`; the CI artifact has
expired, a private copy was re-hashed on 2026-12-14 and matches). ED-009 →
ED-010 → ED-009 is a downgrade by file version; the pinned OTA client accepts
any different file version (the WWAH downgrade lock is not built), but the
Zigbee2MQTT index must offer the lower version explicitly. Check that offer
read-only before installing ED-010. `glsd301p_release_plan.py --rollback-image
--rollback-url` plans it as a `/downgrade` request bound to the pinned SHA-256,
SHA-512 and header version; it needs a reachable device. Baseline the ED-009 unit with the bench
(`baseline`, `soak`) first so `comparison` has evidence to compare.

The sections below are historical: they describe the earlier PR #6 candidate.

## Independent End Device candidate

The current safety-reviewed candidate is PR #6 at exact head:

```text
760c141925f29e517831c92afd61bd9c15e1b7b5
```

Target architecture:

```text
STACK_ARCHIVE=libzb_ed.a
ZB_ED_ROLE=1
ZB_ROUTER_ROLE=0
ZB_MAC_RX_ON_WHEN_IDLE=1
PM_ENABLE=0
ENDPOINT=11
POWER_SOURCE=MAINS
```

Key safety properties verified on that frozen software head include:

- consistent pinned-TC32 SDK/application ABI with compile-time layout gates;
- physical PUSH takeover cancels stale remote Level transitions/moves;
- reserved Zigbee Level `0xFF` is rejected before normalization;
- runtime UART transport is bounded/nonblocking with strict OFF priority;
- startup/fault paths fail closed to confirmed electrical OFF;
- host/runtime/target contract tests and exact-head TC32 build are green.

Same-head CI:

```text
Interoperability boundary and host tests  34276666901  SUCCESS
GL-SD-301P final no-spare readiness       34276666846  SUCCESS
```

Frozen final binary SHA-256:

```text
d6f41fb720002390817b56cc925dae08a657ca9f77b94c72c646af49a7426551
```

Frozen quarantined OTA wrapper SHA-256:

```text
43e6996fb55dd5569f450117ac430b8dd11d35f23a878b4680439f84b65c899b
```

## Current gate

```text
SOFTWARE_GATE            = GREEN
SAFETY_SWEEP_BLOCKERS    = CLOSED
CANARY_DECISION_READY    = YES
LIVE_DEVICE_VALIDATED    = YES (ED-009, 2026-11-14)
GENERAL_RELEASE          = NO
```

The remaining proof is hardware/runtime validation on the exact production
device under the latest bounded authorization in issue #1. Green CI is not
equivalent to a successful live conversion.

Canonical clean-room interface and safety documentation live alongside the
candidate branch/PR. Status history: `STATUS.md`. Evidence: repo `evidence/`
plus raw private captures retained only in their authorized runtime location.

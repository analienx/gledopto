#!/usr/bin/env python3
"""Create a non-executing exact-byte/exact-IEEE GL-SD-301P canary plan.

The output is a review artifact, never an authorization or network action.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
from urllib.parse import urlparse

from glsd301p_final_preflight import (
    VENDOR_RECOVERY_FILE_VERSION,
    VENDOR_RECOVERY_SHA512,
)
from make_glsd301p_ed_ota import TARGET_IEEE, EndDeviceOtaError, validate_ota


class ReleasePlanError(ValueError):
    pass


# Zigbee2MQTT OTA request semantics, verified from the published sources of
# zigbee2mqtt 2.1.3 .. 2.14.3 and zigbee-herdsman 11.2.0:
#  - the request payload `url` is honoured from 2.9.0 (ignored before);
#  - a URL ending in ".json" is read as an OTA *index*; anything else is the
#    firmware file itself, so these plans always point at the .ota file;
#  - a direct firmware URL is served only if newer than the running version,
#    or older when the `/downgrade` topic variant is used (vendor recovery);
#  - a direct firmware URL is NOT hash-checked by Zigbee2MQTT and bypasses the
#    device definition's `ota` flag. The operator must therefore verify that
#    the served bytes match the expected SHA-512 immediately before sending.
Z2M_MIN_VERSION_FOR_URL = "2.9.0"
Z2M_SEMANTICS_SOURCE = "zigbee2mqtt 2.1.3-2.14.3 / zigbee-herdsman 11.2.0 (published dist)"
UPDATE_TOPIC = "zigbee2mqtt/bridge/request/device/ota_update/update"
DOWNGRADE_TOPIC = UPDATE_TOPIC + "/downgrade"

# ED-009 rollback: the hosted-build OTA installed 2026-11-14 (CI artifact
# expired; private copy re-hashed 2026-12-14). Pinned, never taken on trust.
ED009_FILE_VERSION = 0x7F0A0001
ED009_SHA256 = "d93ed2f8d091dbca2f607da2d418767050f9fb0236fca5f5cf3e4629a63e3fd9"
ED009_SHA512 = (
    "b37c5c523d00fba8b45968e15bdc8adbd5fdede64912ca08fe5e8324af6486272554302e3ebeea979b6935f0029bc548d801da3e7fb24f6a0cefb3066c4f76d8"
)


def _valid_url(url: str) -> bool:
    parsed = urlparse(url)
    return parsed.scheme in {"http", "https"} and bool(parsed.netloc)


def _validated_vendor_recovery(preflight: dict, candidate_file_version: object) -> dict:
    """Return the preflight's vendor recovery identity, or raise.

    Zigbee2MQTT does not hash-check direct URLs, so the plan's expected
    SHA-512 is the operator's only byte check: it must be the pinned vendor
    hash, never missing or taken on trust from an edited preflight.
    """
    vendor = preflight.get("vendorRecovery")
    if not isinstance(vendor, dict) or vendor.get("sameModelVendorRecoveryAvailable") is not True:
        raise ReleasePlanError("recovery requested but the preflight has no validated same-model vendor image")
    if vendor.get("sha512") != VENDOR_RECOVERY_SHA512:
        raise ReleasePlanError("preflight vendor recovery SHA-512 is missing or not the pinned vendor image")
    version = vendor.get("fileVersion")
    if type(version) is not int or version != VENDOR_RECOVERY_FILE_VERSION:
        raise ReleasePlanError("preflight vendor recovery fileVersion is missing or not the pinned vendor version")
    if type(candidate_file_version) is not int or not version < candidate_file_version:
        raise ReleasePlanError(
            "vendor recovery must be a strict downgrade from the candidate fileVersion"
        )
    return vendor


def ed009_rollback_request(image: bytes, url: str, candidate_file_version: int) -> dict:
    """Planned /downgrade request back to the pinned ED-009 image, or raise."""
    if not _valid_url(url) or urlparse(url).path.lower().endswith(".json"):
        raise ReleasePlanError("rollback URL must be an explicit http(s) image URL, not an index")
    if hashlib.sha256(image).hexdigest() != ED009_SHA256 or hashlib.sha512(image).hexdigest() != ED009_SHA512:
        raise ReleasePlanError("rollback image is not the pinned ED-009 OTA")
    try:
        version = validate_ota(image, file_version=ED009_FILE_VERSION)["fileVersion"]
    except EndDeviceOtaError as exc:
        raise ReleasePlanError(f"rollback image is not a valid ED-009 End Device OTA: {exc}") from exc
    if not version < candidate_file_version:
        raise ReleasePlanError("ED-009 rollback must be a strict downgrade from the candidate fileVersion")
    return {
        "topic": DOWNGRADE_TOPIC,
        "payload": {"id": TARGET_IEEE, "url": url},
        "isDowngrade": True,
        "expectedServedSha512": ED009_SHA512,
        "expectedFileVersion": version,
        "z2mVerifiesImageHash": False,
        # Reachability is required: a downgrade cannot recover an unbootable image.
        "requiresReachableDevice": True,
    }


def _bound_candidate(candidate: Path, sidecar_path: Path) -> tuple[bytes, dict, str, str, int]:
    """Candidate bytes bound to their quarantine sidecar; version from the OTA header."""
    data = candidate.read_bytes()
    sidecar = json.loads(sidecar_path.read_text(encoding="utf-8"))
    digest256 = hashlib.sha256(data).hexdigest()
    digest512 = hashlib.sha512(data).hexdigest()
    if sidecar.get("targetIeee") != TARGET_IEEE:
        raise ReleasePlanError("candidate sidecar is not locked to the production IEEE")
    if sidecar.get("bytes") != len(data):
        raise ReleasePlanError("candidate byte count differs from quarantine sidecar")
    if sidecar.get("sha256") != digest256 or sidecar.get("sha512") != digest512:
        raise ReleasePlanError("candidate bytes do not match quarantine hashes")
    if sidecar.get("authorizationGranted") is not False:
        raise ReleasePlanError("candidate sidecar authorization must be literal false")
    try:
        header_version = validate_ota(data)["fileVersion"]
    except EndDeviceOtaError as exc:
        raise ReleasePlanError(f"candidate is not a valid End Device OTA: {exc}") from exc
    if sidecar.get("fileVersion") != header_version:
        raise ReleasePlanError("sidecar fileVersion does not match the candidate OTA header")
    return data, sidecar, digest256, digest512, header_version


def build_ed009_upgrade_plan(
    candidate: Path,
    sidecar_path: Path,
    url: str,
    rollback_image: Path,
    rollback_url: str,
) -> dict:
    """Inert plan for the custom-to-custom ED-009 -> candidate upgrade.

    The stock-to-custom preflight does not model this step; its recovery is
    the pinned ED-009 rollback (a /downgrade that needs a reachable device),
    so the rollback is mandatory here.
    """
    if not _valid_url(url) or urlparse(url).path.lower().endswith(".json"):
        raise ReleasePlanError("candidate URL must be an explicit http(s) image URL, not an index")
    if rollback_url == url:
        raise ReleasePlanError("rollback URL must differ from the candidate URL")
    data, sidecar, digest256, digest512, header_version = _bound_candidate(candidate, sidecar_path)
    if not ED009_FILE_VERSION < header_version:
        raise ReleasePlanError("candidate must be newer than the installed ED-009")
    rollback = ed009_rollback_request(rollback_image.read_bytes(), rollback_url, header_version)
    return {
        "schema": 1,
        "planType": "GLSD301P_ED009_UPGRADE_REVIEW",
        "targetIeee": TARGET_IEEE,
        "usesGlobalOverrideIndex": False,
        "installedFileVersion": ED009_FILE_VERSION,
        "candidateUrl": url,
        "candidate": {
            "file": candidate.name,
            "bytes": len(data),
            "sha256": digest256,
            "sha512": digest512,
            "sourceHead": sidecar.get("sourceHead"),
            "fileVersion": header_version,
        },
        "plannedUpdateRequest": {
            "topic": UPDATE_TOPIC,
            "payload": {"id": TARGET_IEEE, "url": url},
            "expectedServedSha512": digest512,
            "z2mVerifiesImageHash": False,
        },
        "plannedRollbackRequest": rollback,
        "authorizationGranted": False,
        "AUTHORIZATION_GRANTED": False,
        "executionPermitted": False,
        "humanAuthorizationRequiredAfterPlan": True,
        "stopBoundary": (
            "This plan is inert. A separate explicit human authorization is required immediately "
            "before any live per-device OTA request; the device must answer as ED-009 "
            "(0x7F0A0001) when it is sent. A candidate that does not boot cannot be rolled back over the air."
        ),
    }


def build_plan(
    candidate: Path,
    sidecar_path: Path,
    preflight_path: Path,
    url: str,
    recovery_url: str | None = None,
    rollback_image: Path | None = None,
    rollback_url: str | None = None,
) -> dict:
    if (rollback_image is None) != (rollback_url is None):
        raise ReleasePlanError("ED-009 rollback needs both the image and its URL")
    if rollback_url is not None and rollback_url in (url, recovery_url):
        raise ReleasePlanError("rollback URL must differ from the candidate and vendor recovery URLs")
    if not _valid_url(url):
        raise ReleasePlanError("candidate URL must be explicit http(s), not a file/global-index path")
    if recovery_url is not None and not _valid_url(recovery_url):
        raise ReleasePlanError("recovery URL must be explicit http(s), not a file/global-index path")
    if recovery_url is not None and recovery_url == url:
        raise ReleasePlanError("recovery URL must differ from the candidate URL")
    for name, value in (("candidate", url), ("recovery", recovery_url)):
        if value is not None and urlparse(value).path.lower().endswith(".json"):
            raise ReleasePlanError(
                f"{name} URL ends in .json; Zigbee2MQTT would read it as an OTA index, not the image"
            )
    # The version ordering the /downgrade recovery relies on comes from the
    # candidate bytes themselves, not from an unbound JSON field.
    data, sidecar, digest256, digest512, header_version = _bound_candidate(candidate, sidecar_path)
    preflight = json.loads(preflight_path.read_text(encoding="utf-8"))
    if preflight.get("targetIeee") != TARGET_IEEE:
        raise ReleasePlanError("preflight target IEEE mismatch")
    if preflight.get("AUTHORIZATION_GRANTED") is not False:
        raise ReleasePlanError("preflight authorization must be literal false")
    if preflight.get("candidate", {}).get("sha256") != digest256:
        raise ReleasePlanError("preflight is not bound to these candidate bytes")
    if preflight.get("candidate", {}).get("fileVersion") != header_version:
        raise ReleasePlanError("preflight fileVersion does not match the candidate OTA header")

    recovery_planned = recovery_url is not None
    vendor = (
        _validated_vendor_recovery(preflight, header_version)
        if recovery_planned
        else None
    )
    decision_ready = preflight.get("CANARY_DECISION_READY") is True and recovery_planned
    request = None
    if decision_ready:
        request = {
            "topic": UPDATE_TOPIC,
            "payload": {"id": TARGET_IEEE, "url": url},
            "expectedServedSha512": digest512,
            "z2mVerifiesImageHash": False,
        }
    recovery_request = None
    if vendor is not None:
        # The vendor image (0x28013001) is LOWER than the custom file version:
        # Zigbee2MQTT serves it only through the /downgrade topic variant.
        # The custom OTA client accepts the downgrade (WWAH off).
        recovery_request = {
            "topic": DOWNGRADE_TOPIC,
            "payload": {"id": TARGET_IEEE, "url": recovery_url},
            "isDowngrade": True,
            "expectedServedSha512": vendor["sha512"],
            "expectedFileVersion": vendor["fileVersion"],
            "z2mVerifiesImageHash": False,
        }
    return {
        "schema": 1,
        "planType": "GLSD301P_EXACT_IEEE_CANARY_REVIEW",
        "targetIeee": TARGET_IEEE,
        "usesGlobalOverrideIndex": False,
        "candidateUrl": url,
        "candidate": {
            "file": candidate.name,
            "bytes": len(data),
            "sha256": digest256,
            "sha512": digest512,
            "sourceHead": sidecar.get("sourceHead"),
            "fileVersion": header_version,
        },
        "softwarePreflightPass": preflight.get("SOFTWARE_PREFLIGHT_PASS") is True,
        "canaryDecisionReady": decision_ready,
        "firstValidCustomBootRiskAccepted": preflight.get("firstValidCustomBootRiskAccepted") is True,
        "plannedUpdateRequest": request,
        "plannedRecoveryRequest": recovery_request,
        "plannedRollbackRequest": (
            ed009_rollback_request(rollback_image.read_bytes(), rollback_url, header_version)
            if rollback_image is not None
            else None
        ),
        "recoveryPlanned": recovery_planned,
        "zigbee2mqtt": {
            "minimumVersionForUrlRequests": Z2M_MIN_VERSION_FOR_URL,
            "semanticsVerifiedFrom": Z2M_SEMANTICS_SOURCE,
            "operatorMustVerifyServedBytesSha512": True,
            "externalConverterRecommended": "devices/gl-sd-301p/zigbee2mqtt/glsd301p_ed.js",
            "externalConverterRequiredForUrlRequests": False,
            # Z2M only offers an image during an explicit request; the
            # device's own periodic query gets NO_IMAGE_AVAILABLE. After an
            # aborted transfer, re-send the same request (it resumes or
            # restarts); the device never retries a recovery by itself.
            "abortedTransferRecovery": "RESEND_SAME_REQUEST",
            "deviceSelfRetriesRecovery": False,
        },
        "authorizationGranted": False,
        "AUTHORIZATION_GRANTED": False,
        "executionPermitted": False,
        "humanAuthorizationRequiredAfterPlan": True,
        "recovery": {
            "sameModelVendorImageAvailable": preflight.get("vendorRecovery", {}).get(
                "sameModelVendorRecoveryAvailable"
            ) is True,
            "postBootRecoverySourceGatePass": preflight.get(
                "postBootVendorRecoverySourceGate", {}
            ).get("pass") is True,
            "firstValidCustomBootRecoveryProven": False,
            "vendorRecoveryFileVersion": preflight.get("vendorRecovery", {}).get("fileVersion"),
            "vendorRecoverySha256": preflight.get("vendorRecovery", {}).get("sha256"),
        },
        "stopBoundary": (
            "This plan is inert. A separate explicit human authorization is required immediately "
            "before any live per-device OTA request; all live tuple/environment gates must be re-read then."
        ),
        "residualRisk": preflight.get("residualRisk"),
    }


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("candidate", type=Path)
    p.add_argument("sidecar", type=Path)
    p.add_argument("preflight", type=Path, nargs="?",
                   help="stock-to-custom preflight; omit with --upgrade-from-ed009")
    p.add_argument("--upgrade-from-ed009", action="store_true",
                   help="plan the custom-to-custom ED-009 upgrade (no stock preflight; "
                   "--rollback-image/--rollback-url required)")
    p.add_argument("--url", required=True)
    p.add_argument(
        "--recovery-url",
        help="explicit http(s) URL of the byte-identical vendor recovery OTA; "
        "without it the plan is never decision-ready",
    )
    p.add_argument("--rollback-image", type=Path, help="the pinned ED-009 OTA, for a planned rollback")
    p.add_argument("--rollback-url", help="explicit http(s) URL serving --rollback-image")
    p.add_argument("--out", type=Path, required=True)
    a = p.parse_args(argv)
    if a.upgrade_from_ed009:
        if a.preflight is not None or a.recovery_url is not None:
            p.error("--upgrade-from-ed009 takes no stock preflight and no vendor recovery URL")
        if a.rollback_image is None or a.rollback_url is None:
            p.error("--upgrade-from-ed009 requires --rollback-image and --rollback-url")
    elif a.preflight is None:
        p.error("the preflight is required unless --upgrade-from-ed009 is given")
    try:
        if a.upgrade_from_ed009:
            plan = build_ed009_upgrade_plan(a.candidate, a.sidecar, a.url,
                                            a.rollback_image, a.rollback_url)
        else:
            plan = build_plan(a.candidate, a.sidecar, a.preflight, a.url, a.recovery_url,
                              a.rollback_image, a.rollback_url)
    except ReleasePlanError as exc:
        p.error(str(exc))
    a.out.write_text(json.dumps(plan, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps(plan, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

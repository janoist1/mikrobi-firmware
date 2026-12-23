"""Verify the FW-003 ledger contract and its link to the host vendor policy."""

import re
import tomllib
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
RIGHTS = {"allowed", "hold", "forbidden"}
PLATFORM_FIELDS = ("host_use", "target_use")
RIGHTS_FIELDS = (*PLATFORM_FIELDS, "commercial_distribution")
DISPOSITIONS = {"port", "rewrite", "use", "replace", "hold", "drop"}
APPROVALS = {"pending-owner", "owner-approved", "existing-host-policy"}
TEXT_FIELDS = (
    "id", "source", "version", "owner", "license", "notice", "disposition",
    "approval", *RIGHTS_FIELDS,
)
ESPRESSIF_TERMS = re.compile(
    r"\b(?:Espressif (?:Modified )?MIT License|LicenseRef-Espressif-Modified-MIT)\b",
    re.IGNORECASE,
)
ESPRESSIF_HOST_EXCLUSIONS = {
    "esp-sr", "esp-audio-codec", "esp-audio-effects", "gmf-fft", "esp-video",
    "esp-image-effects", "esp-new-jpeg", "webrtc-ns-esp-sr",
    "esp-idf", "esp-idf-wifi-binaries", "esp-idf-phy-binaries", "esp-idf-bt-binaries",
}


def load_toml(path):
    with (ROOT / path).open("rb") as stream:
        return tomllib.load(stream)


class ProvenanceTest(unittest.TestCase):
    # Permission requires verified terms for the scoped artifact and platform.
    # Every hold records a verification step and a replacement.
    @classmethod
    def setUpClass(cls):
        ledger = load_toml("docs/provenance/firmware.toml")
        if ledger.get("schema_version") != 1:
            raise ValueError("Expected provenance ledger schema version 1")
        cls.entries = ledger["component"]

    def test_required_fields(self):
        self.assertIsInstance(self.entries, list)
        self.assertTrue(self.entries, "Ledger is empty")
        for entry in self.entries:
            with self.subTest(component=entry.get("id", "<missing id>")):
                for field in TEXT_FIELDS:
                    self.assertIsInstance(entry.get(field), str, f"{field} must be a string")
                    self.assertTrue(entry[field].strip(), f"{field} is empty")
                self.assertRegex(entry["id"], r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
                self.assertIs(type(entry.get("verified")), bool)
                self.assertIsInstance(entry.get("replacement"), str)
                for field, pattern in (("tasks", r"(?:FW|PR)-\d{3}"), ("evidence", r".+:\d+(?:-\d+)?")):
                    self.assertIsInstance(entry.get(field), list)
                    self.assertTrue(entry[field], f"{field} is empty")
                    for item in entry[field]:
                        self.assertIsInstance(item, str)
                        self.assertIsNotNone(re.fullmatch(pattern, item), f"Invalid {field}: {item}")

    def test_unique_ids(self):
        ids = [entry["id"] for entry in self.entries]
        self.assertEqual(len(ids), len(set(ids)), "Duplicate provenance IDs")

    def test_rights_and_dispositions(self):
        for entry in self.entries:
            with self.subTest(component=entry["id"]):
                self.assertIn(entry["disposition"], DISPOSITIONS)
                self.assertIn(entry["approval"], APPROVALS, "Unknown approval")
                if entry["disposition"] == "use":
                    self.assertNotEqual(entry["approval"], "pending-owner",
                                        "Keep pending use decisions on hold")
                if entry["approval"] == "owner-approved":
                    self.assertIn(entry["disposition"], {"use", "port"})
                for field in PLATFORM_FIELDS:
                    self.assertIn(entry[field], RIGHTS | {"not_applicable"}, field)
                self.assertIn(entry["commercial_distribution"], RIGHTS)
                if entry["disposition"] in {"use", "port"}:
                    self.assertIn("allowed", [entry[field] for field in PLATFORM_FIELDS],
                                  "Use and port require an allowed platform")

    def test_platform_rights_match_scopes(self):
        entries = {entry["id"]: entry for entry in self.entries}
        host_only = (
            "sdl3", "host-sdl3-audio", "sdl2-compat", "sdl2-native", "miniaudio",
            "mbedtls", "libwebsockets-host", "host-posix-sockets", "doctest", "uv", "cpython",
        )
        for component in host_only:
            with self.subTest(component=component):
                self.assertEqual(entries[component]["target_use"], "not_applicable")
        for component in ("esp-codec-dev", "esp-cam-sensor", "esp-tflite-micro",
                          "mbedtls-esp-idf", "lwip-esp-idf", "nimble-esp-idf"):
            with self.subTest(component=component):
                self.assertEqual(entries[component]["host_use"], "not_applicable")
        self.assertEqual(entries["host-posix-sockets"]["commercial_distribution"], "forbidden")

    def test_held_items_have_replacements(self):
        for entry in self.entries:
            if entry["disposition"] == "hold" or any(entry[field] == "hold" for field in RIGHTS_FIELDS):
                with self.subTest(component=entry["id"]):
                    self.assertTrue(entry["replacement"].strip(), "Held item needs a replacement")

    def test_holds_require_steps_and_allowed_use_requires_verification(self):
        for entry in self.entries:
            with self.subTest(component=entry["id"]):
                rights = [entry[field] for field in RIGHTS_FIELDS]
                if not entry["verified"] or "hold" in rights or entry["disposition"] == "hold":
                    step = entry.get("verification_step")
                    self.assertIsInstance(step, str, "Held or unverified item needs a verification step")
                    self.assertTrue(step.strip(), "Held or unverified item needs a verification step")
                if not entry["verified"]:
                    self.assertNotIn("allowed", rights)

    def test_reviewed_snapshots_remain_held(self):
        entries = {entry["id"]: entry for entry in self.entries}
        for component in ("esp-idf", "quirc", "webrtc-ns-esp-sr"):
            with self.subTest(component=component):
                entry = entries[component]
                self.assertFalse(entry["verified"])
                self.assertEqual(entry["target_use"], "hold")
                self.assertEqual(entry["commercial_distribution"], "hold")
        self.assertEqual(entries["quirc"]["host_use"], "hold")

    def test_espressif_only_libraries_are_forbidden_on_host(self):
        self.assertLessEqual(ESPRESSIF_HOST_EXCLUSIONS, {entry["id"] for entry in self.entries})
        for entry in self.entries:
            if entry["id"] in ESPRESSIF_HOST_EXCLUSIONS or ESPRESSIF_TERMS.search(entry["license"]):
                with self.subTest(component=entry["id"]):
                    self.assertEqual(entry["host_use"], "forbidden")

    def test_libwebsockets_is_dropped(self):
        entry = next(entry for entry in self.entries if entry["id"] == "libwebsockets-host")
        self.assertEqual(entry["disposition"], "drop")
        self.assertEqual(entry["host_use"], "hold")
        self.assertFalse(entry["verified"])

    def test_vendors_match_allowed_ledger_entries(self):
        entries = {entry["id"]: entry for entry in self.entries}
        vendors = load_toml("docs/quality/host.toml")["vendor"]
        for vendor, policy in vendors.items():
            with self.subTest(vendor=vendor):
                self.assertIn(vendor, entries, "Vendor is missing from the ledger")
                entry = entries[vendor]
                use = "target_use" if policy.get("platform") == "target" else "host_use"
                self.assertEqual(entry[use], "allowed")
                self.assertEqual(entry["disposition"], "use")
                self.assertEqual(entry["version"], policy["version"])
                self.assertEqual(entry["license"], policy["license"])

    def test_bootstrap_versions_match_existing_host_policy(self):
        entries = {entry["id"]: entry for entry in self.entries}
        uv_requirement = (ROOT / "docs/quality/uv-bootstrap.txt").read_text().split()[0]
        self.assertEqual(f"uv=={entries['uv']['version']}", uv_requirement)
        python_version = (ROOT / ".python-version").read_text().strip()
        self.assertEqual(entries["cpython"]["version"], python_version)

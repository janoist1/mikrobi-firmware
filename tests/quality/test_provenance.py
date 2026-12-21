"""Verify the FW-003 ledger contract and its link to the host vendor policy."""

import re
import tomllib
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
RIGHTS = {"allowed", "hold", "forbidden"}
RIGHTS_FIELDS = ("host_use", "target_use", "commercial_distribution")
DISPOSITIONS = {"port", "rewrite", "use", "replace", "hold", "drop"}
TEXT_FIELDS = (
    "id", "source", "version", "owner", "license", "notice", "disposition",
    "approval", *RIGHTS_FIELDS,
)
ESPRESSIF_TERMS = {"ESPRESSIF MIT License", "LicenseRef-Espressif-Modified-MIT"}
ESPRESSIF_ONLY = {
    "esp-sr", "esp-audio-codec", "esp-audio-effects", "gmf-fft", "esp-video",
    "esp-image-effects", "esp-new-jpeg", "webrtc-ns-esp-sr",
}


def load_toml(path):
    with (ROOT / path).open("rb") as stream:
        return tomllib.load(stream)


class ProvenanceTest(unittest.TestCase):
    # Each candidate has one record. Permission requires verified terms.
    # A hold records both the next verification step (if unverified) and a fallback.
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
                for field in RIGHTS_FIELDS:
                    self.assertIn(entry[field], RIGHTS, field)

    def test_held_items_have_replacements(self):
        for entry in self.entries:
            if entry["disposition"] == "hold" or any(entry[field] == "hold" for field in RIGHTS_FIELDS):
                with self.subTest(component=entry["id"]):
                    self.assertTrue(entry["replacement"].strip(), "Held item needs a replacement")

    def test_unverified_items_have_verification_steps_and_no_allowed_use(self):
        for entry in self.entries:
            if not entry["verified"]:
                with self.subTest(component=entry["id"]):
                    step = entry.get("verification_step")
                    self.assertIsInstance(step, str, "Unverified item needs a verification step")
                    self.assertTrue(step.strip(), "Unverified item needs a verification step")
                    self.assertNotIn("allowed", [entry[field] for field in RIGHTS_FIELDS])

    def test_espressif_only_libraries_are_forbidden_on_host(self):
        self.assertLessEqual(ESPRESSIF_ONLY, {entry["id"] for entry in self.entries})
        for entry in self.entries:
            if entry["id"] in ESPRESSIF_ONLY or entry["license"] in ESPRESSIF_TERMS:
                with self.subTest(component=entry["id"]):
                    self.assertEqual(entry["host_use"], "forbidden")

    def test_host_vendors_match_allowed_ledger_entries(self):
        entries = {entry["id"]: entry for entry in self.entries}
        vendors = load_toml("docs/quality/host.toml")["vendor"]
        for vendor, policy in vendors.items():
            with self.subTest(vendor=vendor):
                self.assertIn(vendor, entries, "Host vendor is missing from the ledger")
                entry = entries[vendor]
                self.assertEqual(entry["host_use"], "allowed")
                self.assertEqual(entry["version"], policy["version"])
                self.assertEqual(entry["license"], policy["license"])

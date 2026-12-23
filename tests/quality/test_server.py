"""The private server file of a build: what it needs, and that no value of it leaks into a message."""

import ssl
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools/build"), str(ROOT / "tools/gates")]

import server  # noqa: E402
import t25s  # noqa: E402



def openssl(*arguments, data=None):
    return subprocess.run(["openssl", *arguments], input=data, capture_output=True, check=True,
                          timeout=60).stdout


def certificate(key, authority):
    """A self-signed certificate. The key is new in every run and exists only in memory here."""
    config = ("[req]\ndistinguished_name=n\nx509_extensions=x\nprompt=no\n[n]\nCN=test\n"
              f"[x]\nbasicConstraints=critical,CA:{str(authority).upper()}\n")
    with tempfile.NamedTemporaryFile("w", suffix=".cnf") as file:
        file.write(config)
        file.flush()
        return openssl("req", "-new", "-x509", "-key", "/dev/stdin", "-config", file.name,
                       "-outform", "DER", data=key)


KEY = openssl("genrsa", "2048")
DER = certificate(KEY, authority=True)
GOOD = {"host": '"robot.test"', "address": '"192.0.2.7"', "port": "8443",
        "time_source": '"192.0.2.1"', "anchor": '"ca.bin"'}


class ServerTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        (self.folder / "ca.bin").write_bytes(DER)

    def load(self, certificate=DER, **changes):
        (self.folder / "ca.bin").write_bytes(certificate)
        entries = {name: value for name, value in (GOOD | changes).items() if value is not None}
        path = self.folder / "server.toml"
        path.write_text("".join(f"{name} = {value}\n" for name, value in entries.items()))
        return server.load(path)

    def rejects(self, message, **changes):
        with self.assertRaisesRegex(ValueError, message) as caught:
            self.load(**changes)
        for value in ("robot.test", "192.0.2", "secret"):
            self.assertNotIn(value, str(caught.exception))
        self.assertTrue(caught.exception.__suppress_context__ or caught.exception.__context__ is None)

    def test_a_complete_file_becomes_constants(self):
        text = server.header(self.load(), 1_800_000_000.9)
        self.assertIn('"robot.test", "192.0.2.7", 8443, "192.0.2.1",', text)
        self.assertIn("{1800000000000000}, {1863072000000000}", text)
        self.assertIn(f"built_anchor[] = {{{', '.join(map(str, DER))}}}", text)
        pem = ssl.DER_cert_to_PEM_cert(DER).encode()
        self.assertEqual(self.load(certificate=pem)["anchor"], DER)

    def test_every_missing_or_wrong_entry_stops_the_build(self):
        for name in GOOD:
            self.rejects(f"missing .*{name}", **{name: None})
        self.rejects("unknown entry", password='"secret"')
        for name, value in (("host", '"192.0.2.7"'), ("host", '"secret/x"'), ("host", '""'),
                            ("address", '"robot.test"'), ("address", '"fe80::1%en0"'), ("port", "0"),
                            ("port", "65536"), ("time_source", '"secret host"')):
            self.rejects(f"invalid .*{name}", **{name: value})
        for name, value in (("port", '"8443"'), ("port", "true"), ("host", "5")):
            self.rejects(f"wrong type of .*{name}", **{name: value})
        self.rejects("no valid TOML", host='"secret')

    def test_a_bearer_is_optional_and_stays_out_of_messages(self):
        self.assertIn("sizeof(built_anchor),\n    nullptr};", server.header(self.load(), 0))
        self.assertIn('sizeof(built_anchor),\n    "aZ0._~+/-="};',
                      server.header(self.load(bearer='"aZ0._~+/-="'), 0))
        for value in ('""', '"secret token"', '"secret\\n"', '"secret\\""', '"secret=x"',
                      f'"{"secret" * 100}"'):
            self.rejects("invalid .*bearer", bearer=value)
        self.rejects("wrong type of .*bearer", bearer="5")

    def test_only_one_certificate_and_never_a_key(self):
        pem = ssl.DER_cert_to_PEM_cert(DER).encode()
        self.rejects("private key", certificate=pem + b"-----BEGIN EC PRIVATE KEY-----\n")
        keys = [openssl("rsa", "-outform", "DER", data=KEY),
                openssl("pkcs8", "-topk8", "-nocrypt", "-outform", "DER", data=KEY)]
        shaped = b"\x30\x82\x01\x00" + bytes(256)
        damaged = DER[:4] + b"\x31" + DER[5:]  # Its inner sequence is a set.
        for wrong in (*keys, shaped, damaged, pem * 2, DER * 2, certificate(KEY, authority=False),
                      b"", b"secret", DER + b"\0", DER[:-1], b"-----BEGIN CERTIFICATE-----\nsecret"):
            self.rejects("exactly one certificate", certificate=wrong)
        (self.folder / "server.toml").write_text(
            "".join(f"{name} = {value}\n" for name, value in (GOOD | {"anchor": '"none"'}).items()))
        with self.assertRaisesRegex(ValueError, "anchor cannot be read"):
            server.load(self.folder / "server.toml")

    def test_the_file_stays_outside_the_repository(self):
        with self.assertRaisesRegex(ValueError, "outside the repository"):
            server.load(ROOT / "server.toml")
        with self.assertRaisesRegex(ValueError, "missing or no valid"):
            server.load(self.folder / "absent.toml")

    def test_a_build_without_the_file_knows_no_server(self):
        server.write(self.folder)
        text = (self.folder / "mikrobi/net/built_server.hpp").read_text()
        self.assertIn("built_server = nullptr", text)

    def test_an_option_that_must_be_off_is_checked(self):
        line = "# CONFIG_MBEDTLS_CLIENT_SSL_SESSION_TICKETS is not set"
        t25s.check_config(line, line)
        with self.assertRaisesRegex(ValueError, "without effect"):
            t25s.check_config(line, "CONFIG_MBEDTLS_CLIENT_SSL_SESSION_TICKETS=y")


if __name__ == "__main__":
    unittest.main()

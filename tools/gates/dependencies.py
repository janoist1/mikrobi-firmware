"""Reconcile reviewed wheel artifacts, platform installations and workflow actions."""

import argparse
import hashlib
import json
import re
import sys
import tomllib
from importlib.metadata import Distribution, distributions
from pathlib import Path
from typing import Any
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[2]
HEX = re.compile(r"[0-9a-f]{64}")
PROJECT = "pyproject.toml"
NOTICE_PLATFORMS = {"darwin": "mac", "linux": "linux"}


def load(path: str) -> dict[str, Any]:
    return tomllib.loads((ROOT / path).read_text(encoding="utf-8"))


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def validate_artifacts(package: dict[str, Any], approval: dict[str, Any]) -> None:
    artifacts = {}
    for artifact in [*package["wheels"], *([package["sdist"]] if "sdist" in package else [])]:
        url, checksum = artifact["url"], artifact["hash"]
        parsed = urlsplit(url)
        if (
            parsed.scheme != "https" or parsed.netloc != "files.pythonhosted.org"
            or parsed.query or parsed.fragment or not parsed.path.startswith("/packages/")
            or not checksum.startswith("sha256:") or not HEX.fullmatch(checksum[7:])
            or url in artifacts
        ):
            raise ValueError(f"{package['name']}: invalid artifact origin, digest or duplicate")
        artifacts[url] = checksum
    actual = digest(json.dumps(artifacts, sort_keys=True, separators=(",", ":")).encode())
    if actual != approval["artifacts_sha256"]:
        raise ValueError(f"{package['name']}: locked artifact inventory differs from approval")


def validate_lock(policy: dict[str, Any]) -> None:
    project = load(PROJECT)
    local = project["project"]["name"]
    permitted = policy["packages"]
    seen: set[str] = set()
    for package in load("uv.lock")["package"]:
        name, version, source = (package[key] for key in ("name", "version", "source"))
        if name == local and source in ({"virtual": "."}, {"editable": "."}):
            continue
        entry = permitted.get(name)
        if (
            source != {"registry": policy["registry"]} or not entry
            or entry["version"] != version or not package.get("wheels") or name in seen
        ):
            raise ValueError(f"unlisted wheel dependency, version or source: {name}=={version}")
        validate_artifacts(package, entry)
        seen.add(name)
    if seen != permitted.keys():
        raise ValueError(f"unused allow-list entries: {', '.join(sorted(permitted.keys() - seen))}")
    for requirement in project.get("build-system", {}).get("requires", []):
        name, _, version = requirement.partition("==")
        if name not in permitted or permitted[name]["version"] != version:
            raise ValueError(f"unlisted build dependency: {requirement}")


def validate_terms(name: str, entry: dict[str, Any]) -> None:
    # Old metadata has no SPDX field. Its approval is bound to the reviewed notice bytes.
    expression = entry["metadata_spdx"]
    approved = {expression, f"{expression} AND PSF-2.0"} if expression else {entry["notice_license"]}
    if not entry["license"] or entry["license"] not in approved:
        raise ValueError(f"{name}: declared license disagrees with reviewed terms")
    platform = entry.get("platform")
    if platform not in {None, *NOTICE_PLATFORMS}:
        raise ValueError(f"{name}: unknown package platform")
    supported = {NOTICE_PLATFORMS[platform]} if platform else set(NOTICE_PLATFORMS.values())
    covered = set()
    for key, checksums in entry["notices"].items():
        prefix, separator, _ = key.partition(":")
        if separator and prefix not in NOTICE_PLATFORMS.values():
            raise ValueError(f"{name}: unknown notice platform {prefix}")
        if not isinstance(checksums, list) or not checksums or not all(HEX.fullmatch(x) for x in checksums):
            raise ValueError(f"{name}: invalid or empty notice digest list")
        covered.update({prefix} if separator else supported)
    if not supported <= covered:
        raise ValueError(f"{name}: missing notice declarations for {sorted(supported - covered)}")


def validate_notice_files(name: str, wheel: Distribution, notices: dict[str, list[str]],
                          platform: str = sys.platform) -> None:
    files = {str(path): path for path in wheel.files or []}
    metadata = [
        path.removesuffix("/METADATA") for path in files if path.endswith(".dist-info/METADATA")
    ]
    if len(metadata) != 1:
        raise ValueError(f"{name}: expected one distribution metadata directory")
    for notice, checksums in notices.items():
        key, separator, term = notice.partition(":")
        if separator:
            if key != NOTICE_PLATFORMS[platform]:
                continue
            notice = term
        relative = Path(notice)
        if relative.is_absolute() or ".." in relative.parts:
            raise ValueError(f"{name}: invalid notice path")
        exact = f"{metadata[0]}/{notice}" if notice.startswith(("LICENSE", "licenses/")) else notice
        file = files.get(exact)
        if file is None or not file.locate().is_file():
            raise ValueError(f"missing installed notice for {name}: {notice}")
        data = file.locate().read_bytes()
        if not data.strip() or digest(data) not in checksums:
            raise ValueError(f"{name}: installed notice digest mismatch: {notice}")


def validate_installation(
    policy: dict[str, Any], wheels: list[Distribution], local: str, platform: str,
) -> None:
    entries = {
        name: entry for name, entry in policy["packages"].items()
        if entry.get("platform", platform) == platform
    }
    installed: dict[str, Distribution] = {}
    for wheel in wheels:
        name = re.sub(r"[-_.]+", "-", wheel.name.lower())
        if name == local:
            continue
        if name in installed:
            raise ValueError(f"duplicate installed distribution: {name}")
        installed[name] = wheel
    if installed.keys() != entries.keys():
        raise ValueError(
            f"installed distribution mismatch: missing {sorted(entries.keys() - installed.keys())}, "
            f"extra {sorted(installed.keys() - entries.keys())}"
        )
    for name, entry in entries.items():
        wheel = installed[name]
        if wheel.version != entry["version"]:
            raise ValueError(f"unexpected installed version for {name}")
        if wheel.metadata.get("License-Expression", "") != entry["metadata_spdx"]:
            raise ValueError(f"{name}: installed SPDX metadata differs from approval")
        validate_notice_files(name, wheel, entry["notices"], platform)


def validate_actions(policy: dict[str, Any], workflows: list[Path]) -> None:
    import yaml
    from yaml.nodes import MappingNode, ScalarNode, SequenceNode

    approved = policy["actions"]
    seen = set()
    for path in workflows:
        try:
            pending = [yaml.compose(path.read_text(), Loader=yaml.SafeLoader)]
        except yaml.YAMLError:
            raise ValueError(f"{path.name}: invalid workflow YAML") from None
        visited = set()
        while pending:
            node = pending.pop()
            if node in visited:
                continue
            visited.add(node)
            if isinstance(node, SequenceNode):
                pending.extend(node.value)
            if isinstance(node, MappingNode):
                for key, value in node.value:
                    pending.extend((key, value))
                    if not isinstance(key, ScalarNode) or key.value != "uses":
                        continue
                    action, _, revision = (value.value if isinstance(value, ScalarNode) else "").partition("@")
                    entry = approved.get(action)
                    if (not entry or not re.fullmatch(r"[0-9a-f]{40}", revision)
                            or revision != entry["revision"] or entry["license"] != "MIT"):
                        raise ValueError(f"{path.name}: unapproved workflow action or revision")
                    seen.add(action)
    if approved.keys() != seen:
        raise ValueError("unused workflow action approvals")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--installed", action="store_true")
    args = parser.parse_args()
    policy = load("docs/quality/dependencies.toml")
    validate_lock(policy)
    for name, entry in policy["packages"].items():
        validate_terms(name, entry)
    if args.installed:
        validate_installation(policy, list(distributions()), load(PROJECT)["project"]["name"], sys.platform)
        validate_actions(policy, sorted((ROOT / ".github/workflows").glob("*.y*ml")))
    print(f"Verified {len(policy['packages'])} locked wheel entries")


if __name__ == "__main__":
    try:
        main()
    except (OSError, KeyError, TypeError, ValueError) as error:
        sys.exit(f"Dependency allow-list: {error}")

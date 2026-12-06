"""Check a saved P4 manifest against a local application image."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
from urllib.parse import parse_qs, urlsplit


MANIFEST_LIMIT = 8192
APP_SLOT_LIMIT = 0x600000
ESP32_P4_CHIP_ID = 18
APP_DESC_OFFSET = 24 + 8
APP_DESC_SIZE = 256
PROFILE_REVISIONS = {"V1.3": (1, 199), "V3.2": (301, 399), "V3.2-C5": (301, 399)}


def unique_fields(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate JSON field")
        result[key] = value
    return result


def read_manifest(path):
    with path.open("rb") as source:
        data = source.read(MANIFEST_LIMIT + 1)
    if not data or len(data) > MANIFEST_LIMIT:
        raise ValueError("manifest must contain 1 to 8192 bytes")
    envelope = json.loads(data.decode("utf-8"), object_pairs_hook=unique_fields)
    if not isinstance(envelope, dict) or envelope.get("ok") is not True:
        raise ValueError("manifest must report ok=true")
    release = envelope.get("release")
    if not isinstance(release, dict) or release.get("family", "p4") != "p4":
        raise ValueError("manifest must contain a P4 release")
    return release


def hex_field(release, name, length):
    value = release.get(name)
    if not isinstance(value, str) or re.fullmatch(f"[0-9a-f]{{{length}}}", value) is None:
        raise ValueError(f"{name} must be {length} lowercase hexadecimal characters")
    return value


def https_url(value):
    if not isinstance(value, str) or not value or len(value) > 191 or not value.isascii():
        raise ValueError("invalid HTTPS URL")
    if any(ord(char) <= 32 or ord(char) == 127 or char == "\\" for char in value):
        raise ValueError("invalid HTTPS URL")
    url = urlsplit(value)
    if url.scheme != "https" or not url.hostname or url.username is not None or url.fragment:
        raise ValueError("expected HTTPS URL without user credentials or a fragment")
    if url.port == 0:
        raise ValueError("invalid HTTPS port")
    return url


def verify(release, image_file, *, profile, hardware_revision, chip_revision, origin):
    version = release.get("firmware_version")
    if not isinstance(version, str) or len(version) > 31 or not re.fullmatch(r"P[1-9][0-9]*(?:\.[0-9]+){2,3}", version):
        raise ValueError("invalid P4 firmware_version")
    if any(int(part) > 0xFFFFFFFF for part in version[1:].split(".")):
        raise ValueError("firmware version component is out of range")
    if release.get("hardware_profile") != profile or release.get("hardware_revision") != hardware_revision:
        raise ValueError("board profile or hardware revision mismatch")
    if not re.fullmatch(r"[A-Za-z0-9._-]{1,7}", hardware_revision):
        raise ValueError("invalid expected hardware revision")

    image_sha256 = hex_field(release, "image_sha256", 64)
    if hex_field(release, "release_id", 64) != image_sha256:
        raise ValueError("release ID does not match image SHA-256")
    elf_sha256 = hex_field(release, "app_elf_sha256", 64)
    hex_field(release, "source_commit", 40)
    if release.get("source_dirty") is not False:
        raise ValueError("P4 release must report a clean source build")

    url = https_url(release.get("image_url"))
    expected_origin = https_url(origin)
    if expected_origin.path not in ("", "/") or expected_origin.query:
        raise ValueError("expected origin must contain only an HTTPS host and optional port")
    if (url.hostname, url.port or 443) != (expected_origin.hostname, expected_origin.port or 443):
        raise ValueError("image origin mismatch")
    if url.path != f"/api/p4/ota/images/{image_sha256}.bin":
        raise ValueError("image path does not match the release SHA-256")
    device_ids = parse_qs(url.query, strict_parsing=True, max_num_fields=1).get("device_id", [])
    if len(device_ids) != 1 or not re.fullmatch(r"[0-9a-f]{16}", device_ids[0]):
        raise ValueError("missing or invalid manifest device binding")

    size = release.get("size")
    if type(size) is not int or not APP_DESC_OFFSET + APP_DESC_SIZE <= size <= APP_SLOT_LIMIT:
        raise ValueError("invalid image size for the 6 MiB application slot")
    minimum = release.get("image_chip_revision_min")
    maximum = release.get("image_chip_revision_max")
    board_minimum, board_maximum = PROFILE_REVISIONS[profile]
    if (type(minimum) is not int or type(maximum) is not int or
            not board_minimum <= minimum <= chip_revision <= maximum <= board_maximum):
        raise ValueError("manifest chip revision range does not match the target")

    with image_file.open("rb") as source:
        image = source.read(size + 1)
    if len(image) != size:
        raise ValueError("local image size does not match the manifest")
    if hashlib.sha256(image).hexdigest() != image_sha256:
        raise ValueError("local image SHA-256 does not match the manifest")
    if image[0] != 0xE9 or not 1 <= image[1] <= 16 or struct.unpack_from("<H", image, 12)[0] != ESP32_P4_CHIP_ID:
        raise ValueError("expected an ESP32-P4 application image")
    if struct.unpack_from("<HH", image, 15) != (minimum, maximum):
        raise ValueError("image header revision range does not match the manifest")
    first_segment_size = struct.unpack_from("<I", image, 28)[0]
    if not APP_DESC_SIZE <= first_segment_size <= len(image) - APP_DESC_OFFSET:
        raise ValueError("invalid first application segment size")
    if struct.unpack_from("<I", image, APP_DESC_OFFSET)[0] != 0xABCD5432:
        raise ValueError("image lacks the ESP-IDF application description")
    image_version = image[APP_DESC_OFFSET + 16:APP_DESC_OFFSET + 48].split(b"\0", 1)[0].decode("ascii")
    if image_version != version:
        raise ValueError("application version does not match the manifest")
    if image[APP_DESC_OFFSET + 144:APP_DESC_OFFSET + 176].hex() != elf_sha256:
        raise ValueError("application ELF SHA-256 does not match the manifest")

    return {"family": "p4", "firmware_version": version, "hardware_profile": profile,
            "hardware_revision": hardware_revision, "size": size, "image_sha256": image_sha256}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("image", type=Path)
    parser.add_argument("--profile", required=True, choices=PROFILE_REVISIONS)
    parser.add_argument("--hardware-revision", required=True)
    parser.add_argument("--chip-revision", required=True, type=int, help="eFuse revision encoded as major * 100 + minor")
    parser.add_argument("--origin", required=True, help="expected release service HTTPS origin")
    args = parser.parse_args()
    try:
        result = verify(read_manifest(args.manifest), args.image, profile=args.profile,
                        hardware_revision=args.hardware_revision, chip_revision=args.chip_revision,
                        origin=args.origin)
    except (OSError, ValueError, RecursionError) as error:
        print(f"Manifest verification failed: {error}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())

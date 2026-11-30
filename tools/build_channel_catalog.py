"""Build a bounded, hash-indexed Flipper SD catalogue from meshcore-channels JSON."""
import argparse
import base64
import hashlib
import json
import struct
from pathlib import Path

MAGIC = b"MCCAT001"
EXTRA = (
    "#pikachu-messages",
    "#tgmeshtest",
    "#eastsidemesh",
    "#michmesh",
    "#pikachu-monitor",
)


def build(source: Path) -> bytes:
    data = json.loads(source.read_text())
    if data.get("license") != "CC0-1.0":
        raise ValueError("expected CC0 catalogue")
    buckets: list[list[tuple[str, bytes]]] = [[] for _ in range(256)]
    seen = set()
    for row in [*data["channels"], *({"channel": name} for name in EXTRA)]:
        name = row["channel"]
        # The app's Public switch owns this built-in key independently.
        if name.lower() == "public":
            continue
        encoded = name.encode("ascii")
        if not 1 <= len(encoded) <= 32 or name in seen:
            if name in seen:
                continue
            raise ValueError(f"invalid channel name: {name!r}")
        seen.add(name)
        if name.startswith("#"):
            key = hashlib.sha256(encoded).digest()[:16]
        else:
            key = base64.b64decode(row["key"], validate=True)
            if len(key) != 16:
                raise ValueError(f"invalid explicit key: {name}")
        bucket = hashlib.sha256(key).digest()[0]
        buckets[bucket].append((name, key))
    body = bytearray()
    offsets = []
    base = 12 + 257 * 4
    for bucket in buckets:
        offsets.append(base + len(body))
        for name, key in sorted(bucket):
            encoded = name.encode("ascii")
            body.append(len(encoded))
            body.extend(key)
            body.extend(encoded)
    offsets.append(base + len(body))
    if max(map(len, buckets)) > 32 or len(body) + base > 65536 * 2:
        raise ValueError("catalogue exceeds decoder bounds")
    return MAGIC + struct.pack("<I", len(seen)) + struct.pack("<257I", *offsets) + body


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="pinned channels-unique.json snapshot")
    parser.add_argument("output", type=Path, help="SD channels.bin output")
    args = parser.parse_args()
    args.output.write_bytes(build(args.source))

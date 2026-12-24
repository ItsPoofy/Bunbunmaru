"""Build release payloads from public binaries and the port's explicit UI list."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct


def package(config, build, assets, output):
    game, version = config["game"], config["version"]
    if not re.fullmatch(r"[a-z0-9]+", game) or not re.fullmatch(r"\d{1,3}\.\d{1,3}\.\d{1,3}", version):
        raise ValueError("Invalid port or release number")
    stamp = f"{game.upper()}-3DS assets {config['format']}"
    if config["assets"] and (assets / "asset-version.txt").read_text().strip() != stamp:
        raise ValueError("Asset format does not match the release")
    binary = build / (game + ".3dsx")
    with binary.open("rb") as stream:
        header = stream.read(44)
    if header[:4] != b"3DSX" or (len(header) >= 44 and struct.unpack_from("<H", header, 4)[0] >= 44
                                 and struct.unpack_from("<I", header, 40)[0]):
        raise ValueError("Expected a public 3DSX without embedded game assets")
    entries = {binary.name: binary}
    if int(config["title"], 0):
        entries[game + ".cia"] = build / (game + ".cia")
    for name in config["assets"]:
        if not re.fullmatch(r"(?:en/|ui/|variants/en/ui/)?[a-z0-9-]+\.bin", name):
            raise ValueError(f"Unsupported UI file {name}")
        entries["assets/" + name] = assets / name
    if output.exists() and any(output.iterdir()):
        raise ValueError("Use an empty output directory")
    output.mkdir(parents=True, exist_ok=True)
    lines = [f"BUN1 {game} {version} {config['format']}"]
    for name, source in entries.items():
        if not 0 < source.stat().st_size <= 128 * 1024 * 1024:
            raise ValueError(f"Invalid size for {name}")
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        target = digest + ".bin" if name.startswith("assets/") else name
        shutil.copyfile(source, output / target)
        lines.append(f"{digest} {source.stat().st_size} {name}")
    (output / "bunbunmaru.txt").write_bytes(("\n".join(lines) + "\n").encode("ascii"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("config", "build", "assets", "output"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    package(json.loads(args.config.read_text()), args.build, args.assets, args.output)

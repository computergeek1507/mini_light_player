#!/usr/bin/env python3
"""Raspberry Pi's list of operating systems, for building our image on theirs.

  os_list.py base LIST                  prints the address of the newest Lite image and the
                                        SHA-256 it has once unpacked
  os_list.py manifest LIST IMAGE URL    prints a list with only our IMAGE.img.xz, found at URL

Raspberry Pi Imager offers to set up Wi-Fi, a user and SSH only for images that
come with such a list.
"""
import datetime
import hashlib
import json
import os
import subprocess
import sys


def entries(items):
    for item in items:
        yield item
        yield from entries(item.get("subitems", []))


def lite(listing):
    found = [e for e in entries(listing["os_list"]) if "/raspios_lite_arm64/" in e.get("url", "")]
    if not found:
        sys.exit("Raspberry Pi OS Lite (64-bit) is not in the list any more.")
    return max(found, key=lambda e: e["release_date"])


def sha256(stream):
    digest, size = hashlib.sha256(), 0
    while block := stream.read(1 << 20):
        digest.update(block)
        size += len(block)
    return digest.hexdigest(), size


def manifest(listing, image, url):
    # Boards, and how it is customised, are those of the image ours is made from.
    base = lite(listing)
    with open(image, "rb") as f:
        packed_sha, packed_size = sha256(f)
    with subprocess.Popen(["xz", "-dc", image], stdout=subprocess.PIPE) as xz:
        sha, size = sha256(xz.stdout)
    if xz.returncode != 0:
        sys.exit(f"{image} is damaged.")
    entry = {
        "name": "Mini Light Player",
        "description": "Plays xLights sequences. Raspberry Pi OS Lite (64-bit) with the player installed",
        "icon": base["icon"],
        "url": url,
        "website": "https://github.com/computergeek1507/mini_light_player",
        "release_date": datetime.date.today().isoformat(),
        "extract_size": size,
        "extract_sha256": sha,
        "image_download_size": packed_size,
        "image_download_sha256": packed_sha,
        "devices": base["devices"],
        "init_format": base["init_format"],
    }
    if "architecture" in base:
        entry["architecture"] = base["architecture"]
    # The player runs without anyone having an account, so that is a choice.
    if capabilities := [c for c in base.get("capabilities", []) if c != "user_required"]:
        entry["capabilities"] = capabilities
    boards = [d for d in listing["imager"]["devices"] if set(d.get("tags", [])) & set(base["devices"])]
    return {"imager": {"devices": boards}, "os_list": [entry]}


def main():
    command, path, *rest = sys.argv[1:]
    with open(path, encoding="utf-8") as f:
        listing = json.load(f)
    if command == "base":
        base = lite(listing)
        print(base["url"], base["extract_sha256"])
    else:
        json.dump(manifest(listing, *rest), sys.stdout, indent=2)
        print()


main()

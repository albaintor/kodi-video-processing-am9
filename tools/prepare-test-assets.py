#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Fetch exact legacy test inputs to a caller-owned directory, not into the image.

Amlogic redistribution terms are pending. This is a local development
recipe; do not redistribute its resulting vendor-runtime ZIP without rights.
"""
import argparse
from contextlib import contextmanager
import hashlib
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request

LEGACY_MODELS = "https://raw.githubusercontent.com/albaintor/CoreELEC/b30e71bbfd7260eeae6a7e7d86510a029da70233/projects/Amlogic-ce/packages/linux-drivers/amlogic/libadla-aml/sources/"
MODELS = {
    'hd/if0.adla': '39a06d236d0b39fffa7268bdffacf34fe88f3bf27b31374cdd9ea1e1206def28',
    'hd/if1.adla': '2e85608d7decbdf0fea3d623deb34bb75029eef7729afb118e5cc84561276731',
    'hd/if2.adla': 'a5f2b25e6a11973739b4370f4b5e7542c84a73742cd5ebed1ddcda9bbb4ec464',
    'hd/if3.adla': 'f8b77216f8f5be5834132219bdd3857f81657879c930e3a6e0bcfe0b213c9d84',
    'if0.adla': '5be55d0428bdba37b896bcb198298cb92fd24b9c05c265b65b7bec150693278a',
    'if1.adla': '6c2b0ed41a765a9fc1519575f9de3d66ab48ccb5498aec5134fed85c9d02e761',
    'if2.adla': '9ffccfaa2a8b85ecfe6ba1b358b05f77684b0115083de464494953c0eca2fc70',
    'if3.adla': '2604263156ef6f3f6bf116a682e6135fce627451d08c015dafcea726a2048e92',
    'ultimate/if0.adla': '6aa05cc700648d0b6c6a75e2c79cfacdd836fe20adc6bc2f61004945697ed103',
    'ultimate/if1.adla': '282f76a75cc36b2bcb27076b1a0754cc3e5da6f876a8534a52e8138c9b1fc8dc',
    'ultimate/if2.adla': '39747b2b7568e9c05213f3c7dd2ef2caa142030410752a3c7e06f9d1151aaf00',
    'ultimate/if3.adla': '5eacb60edc43b12f389cebea42442e6b95f387e4e902fd7cc9dcb84c8750a47b',
}
GPU = ("https://raw.githubusercontent.com/nihui/rife-ncnn-vulkan/a7532fc3f9f8f008cd6eecd6f2ffe2a9698e0cf7/models/rife-v4.6/flownet.bin",
       "f334ed2260149ce0188a6dcf049844e8b0cdd912e01cbcfb63553157d2508958")
ADLA = ("https://raw.githubusercontent.com/numbqq/libadla_deb_aml/87fb5800051e73f274b60db272c43aad21d465c0/jammy/arm64/VIM4/libadla_0.6-202409_arm64.deb",
        "1ef9b01f184d738c5fb00b1c8e5c5df74bf516725e253e78f4923cd78c3403d6")
EDGE = ("https://github.com/jens-duttke/edge264-mvc/archive/4da0fc1c2b1134e5aebb330ba4146d5e5e69f255.tar.gz",
        "c5882ee4d185781f6c38d4d11f9920226865806b80a3e5f44ecd346c392b2894")

def fetch(target, url, expected):
    def valid(path):
        return path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == expected
    if valid(target):
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as out:
        temporary = Path(out.name)
        try:
            print("Fetching", target.name, flush=True)
            with urllib.request.urlopen(url, timeout=120) as source:
                shutil.copyfileobj(source, out)
            out.flush()
            if not valid(temporary):
                raise ValueError(f"SHA256 mismatch: {url}")
            temporary.replace(target)
        finally:
            temporary.unlink(missing_ok=True)

@contextmanager
def open_compressed_tar(compressed, program):
    # CoreELEC's host Python may be built without lzma or zlib. Both xz
    # and gzip are already required host tools; no Python modules or
    # additional CoreELEC packages are needed for these local test assets.
    with tempfile.TemporaryFile() as raw:
        subprocess.run([program, "-dc"], stdin=compressed, stdout=raw, check=True)
        raw.seek(0)
        with tarfile.open(fileobj=raw, mode="r:") as archive:
            yield archive

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    root = args.directory.resolve()
    root.mkdir(parents=True, exist_ok=True)
    local = Path(__file__).resolve().parent
    fetch(root / "flownet.bin", *GPU)
    shutil.copyfile(local / "LICENSE.rife-gpu", root / "LICENSE.model")
    adla = root / "adla"
    adla.mkdir(exist_ok=True)
    fetch(root / "libadla.deb", *ADLA)
    # Exact pinned archive; extract only requested regular files, never run
    # package maintainer scripts or install anything on the build host.
    with tempfile.TemporaryFile() as raw:
        subprocess.run(["ar", "p", str(root / "libadla.deb"), "data.tar.xz"],
                       stdout=raw, check=True)
        raw.seek(0)
        with open_compressed_tar(raw, "xz") as archive:
            wanted = ("usr/include/nn_sdk.h", "usr/lib/aarch64-linux-gnu/libadla.so",
                      "usr/lib/aarch64-linux-gnu/libnnsdk.so")
            for name in wanted:
                member = next(m for m in archive.getmembers() if m.name.lstrip("./") == name)
                source = archive.extractfile(member)
                if not member.isfile() or source is None:
                    raise ValueError(f"Missing regular file: {name}")
                target = adla / name
                target.parent.mkdir(parents=True, exist_ok=True)
                with target.open("wb") as out:
                    shutil.copyfileobj(source, out)
    for name, sha in MODELS.items():
        fetch(adla / name, LEGACY_MODELS + name, sha)
    shutil.copyfile(local / "LICENSE.rife-adla", adla / "LICENSE.rife")
    fetch(root / "edge264.tar.gz", *EDGE)
    edge = root / "edge264"
    edge.mkdir(exist_ok=True)
    with (root / "edge264.tar.gz").open("rb") as compressed, \
            open_compressed_tar(compressed, "gzip") as archive:
        for member in archive.getmembers():
            _, _, name = member.name.partition("/")
            # Only the pinned decoder's source/header/license are needed.
            if not member.isfile() or not (name.startswith("src/") or
                    name in ("edge264mvc.h", "LICENSE_BSD.txt")):
                continue
            if ".." in Path(name).parts:
                raise ValueError("Invalid archive path")
            target = edge / name
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("wb") as out:
                shutil.copyfileobj(archive.extractfile(member), out)
    print("Local test inputs ready:", root)

if __name__ == "__main__":
    main()

"""Ubuntu 22.04's libraries and headers for x86_64, unpacked into a folder
for a Linux build made on another system (ghc.py build --linux): the release
baseline CI builds on, glibc 2.35 and GCC 12's libstdc++.

The packages are .github/linux-deps.sh's libraries, with what they need to
link: each one's Depends, followed through libraries and headers only, as
Ubuntu's index names them. Every package is checked against the index's
SHA256, unpacked as it is, and its links to absolute paths made relative so
they stay inside the folder.

    sysroot.py <folder>
"""

import hashlib
import io
import lzma
import re
import shutil
import sys
import tarfile
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

try:
    from compression import zstd
except ImportError:
    from backports import zstd

MIRROR = "https://mirrors.edge.kernel.org/ubuntu"
SUITES = ["jammy", "jammy-updates"]  # a later one's version wins
COMPONENTS = ["main", "universe"]
DEPS_SCRIPT = Path(__file__).resolve().parent.parent / ".github" / "linux-deps.sh"
# CI's compiler packages, for the libraries in them.
TOOLCHAIN = ["libc6-dev", "libstdc++-12-dev", "libgcc-12-dev", "linux-libc-dev"]


def wanted():
    """linux-deps.sh's libraries and headers, and the C and C++ runtimes."""
    names = set(TOOLCHAIN)
    text = DEPS_SCRIPT.read_text().replace("\\\n", " ")
    for line in text.splitlines():
        if "apt-get install" in line:
            names.update(n for n in line.split() if re.fullmatch(r"lib[\w.+-]*|[\w.+-]+-dev|wayland-protocols", n))
    return sorted(names)


def fetch(url):
    """url's bytes, tried three times: a mirror stalls now and then."""
    for attempt in range(3):
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                return response.read()
        except OSError:
            if attempt == 2:
                raise


def index():
    """Every package in the suites, by name, and what provides each virtual one."""
    packages, provides = {}, {}
    for suite in SUITES:
        for component in COMPONENTS:
            text = lzma.decompress(fetch(f"{MIRROR}/dists/{suite}/{component}/binary-amd64/Packages.xz")).decode()
            for stanza in text.split("\n\n"):
                fields = dict(re.findall(r"^([\w-]+): (.*)$", stanza, re.M))
                if "Package" not in fields:
                    continue
                packages[fields["Package"]] = fields
                for virtual in fields.get("Provides", "").split(","):
                    if virtual.strip():
                        provides.setdefault(virtual.split()[0], fields["Package"])
    return packages, provides


def needed(packages, provides):
    """The wanted packages and what they depend on, through libraries and
    headers only: no tools, interpreters or the LLVM Mesa runs on."""
    def follow(name):
        return (name.startswith("lib") or name.endswith("-dev") or name.endswith("-base")) and \
            not re.match(r"libllvm|libpython|libperl|libclang", name)

    found, queue = set(), list(wanted())
    while queue:
        name = queue.pop()
        name = name if name in packages else provides.get(name, name)
        if name in found:
            continue
        if name not in packages:
            sys.exit(f"{name}: not in Ubuntu 22.04's index")
        found.add(name)
        fields = packages[name]
        for group in (fields.get("Depends", "") + "," + fields.get("Pre-Depends", "")).split(","):
            options = [o.split()[0].split(":")[0] for o in group.split("|") if o.strip()]
            choice = next((o for o in options if o in packages or o in provides), None)
            if choice and follow(choice):
                queue.append(choice)
    return sorted(found)


def unpack(deb, root):
    """A .deb's data into root, its absolute links made relative to root."""
    data = io.BytesIO(deb)
    if data.read(8) != b"!<arch>\n":
        raise ValueError("not a .deb")
    while header := data.read(60):
        name, size = header[:16].decode().strip().rstrip("/"), int(header[48:58])
        body = data.read(size)
        data.read(size % 2)
        if not name.startswith("data.tar"):
            continue
        stream = io.BytesIO(body)
        archive = tarfile.open(fileobj=zstd.ZstdFile(stream) if name.endswith(".zst") else stream, mode="r|*")
        for member in archive:
            if member.issym() and member.linkname.startswith("/"):
                depth = len(Path(member.name.lstrip("./")).parts) - 1
                member.linkname = "../" * depth + member.linkname.lstrip("/")
            archive.extract(member, root, filter="tar")
        return
    raise ValueError("no data.tar in it")


def build(root):
    """The sysroot in root, made again only when the wanted packages change:
    .packages there lists them, then every package unpacked and its version."""
    root = Path(root)
    stamp = root / ".packages"
    want = "wanted: " + " ".join(wanted()) + "\n"
    if stamp.exists() and stamp.read_text().startswith(want):
        return
    if root.exists():
        shutil.rmtree(root)
    packages, provides = index()
    names = needed(packages, provides)
    root.mkdir(parents=True)
    tty = sys.stderr.isatty()
    # Fetched side by side, unpacked in order, so the folder is the same however they arrive.
    with ThreadPoolExecutor(8) as pool:
        debs = pool.map(lambda name: fetch(f"{MIRROR}/{packages[name]['Filename']}"), names)
        for i, (name, deb) in enumerate(zip(names, debs)):
            if tty:
                print(f"\r  sysroot  {i + 1}/{len(names)} {name}\033[K", end="", file=sys.stderr)
            if hashlib.sha256(deb).hexdigest() != packages[name]["SHA256"]:
                sys.exit(f"\n{name}: sha256 does not match Ubuntu's index")
            unpack(deb, root)
    print(("\r\033[K" if tty else "") + f"  sysroot  {len(names)} Ubuntu 22.04 packages", file=sys.stderr)
    stamp.write_text(want + "".join(f"{n} {packages[n]['Version']}\n" for n in names))


if __name__ == "__main__":
    build(sys.argv[1])

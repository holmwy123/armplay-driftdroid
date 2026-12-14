#!/usr/bin/env python3
"""Bundles Termux's clang and lld (aarch64, built to run on Android) with every library they need, so
ArmPlay can compile on the phone. Termux's repository keeps only the newest version of each package, so
the bundle is what CI mirrors into the toolkit-dev release; versions.txt records what went in.

usage: termux_bundle.py OUT_DIR PACKAGE...   (e.g. clang lld)
The files land in OUT_DIR/{bin,lib,include,...} as they sit under Termux's prefix.
"""
import io, lzma, os, sys, tarfile, urllib.request, gzip

REPO = "https://packages.termux.dev/apt/termux-main"
INDEX = REPO + "/dists/stable/main/binary-aarch64/Packages"
PREFIX = "./data/data/com.termux/files/usr/"
# Packages the compiler does not need to compile and link (shells, docs, Python bindings...).
SKIP = {"libandroid-glob", "termux-tools", "bash", "dash", "coreutils", "python", "ndk-sysroot", "binutils",
        "make", "libc++utils"}


def fetch(url):
    with urllib.request.urlopen(url, timeout=120) as r:
        return r.read()


def parse_index(text):
    packages = {}
    for block in text.split("\n\n"):
        fields = {}
        key = None
        for line in block.splitlines():
            if line.startswith(" ") and key:
                fields[key] += "\n" + line.strip()
            elif ":" in line:
                key, value = line.split(":", 1)
                fields[key] = value.strip()
        if "Package" in fields:
            packages[fields["Package"]] = fields
    return packages


def depends(fields):
    out = []
    for part in (fields.get("Depends", "") + "," + fields.get("Pre-Depends", "")).split(","):
        part = part.strip()
        if not part:
            continue
        name = part.split("|")[0].strip().split(" ")[0].split(":")[0]
        out.append(name)
    return out


def ar_members(data):
    assert data[:8] == b"!<arch>\n", "not a .deb"
    pos = 8
    while pos < len(data):
        header = data[pos:pos + 60]
        name = header[:16].decode().strip().rstrip("/")
        size = int(header[48:58].decode().strip())
        yield name, data[pos + 60:pos + 60 + size]
        pos += 60 + size + (size & 1)


def main():
    out, wanted = sys.argv[1], sys.argv[2:]
    index = parse_index(fetch(INDEX).decode())
    todo, seen = list(wanted), []
    while todo:
        name = todo.pop()
        if name in seen or name in SKIP:
            continue
        if name not in index:
            print(f"note: {name} is not a package here (virtual or optional), skipped")
            continue
        seen.append(name)
        todo.extend(depends(index[name]))
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "versions.txt"), "w") as versions:
        for name in sorted(seen):
            fields = index[name]
            print(f"{name} {fields['Version']}")
            versions.write(f"{name} {fields['Version']}\n")
            deb = fetch(REPO + "/" + fields["Filename"])
            for member, payload in ar_members(deb):
                if not member.startswith("data.tar"):
                    continue
                if member.endswith(".xz"):
                    payload = lzma.decompress(payload)
                elif member.endswith(".gz"):
                    payload = gzip.decompress(payload)
                with tarfile.open(fileobj=io.BytesIO(payload)) as tar:
                    for info in tar.getmembers():
                        if not info.name.startswith(PREFIX):
                            continue
                        rel = info.name[len(PREFIX):]
                        if not rel or rel.startswith(("share/doc", "share/man", "share/info", "lib/python")):
                            continue
                        info.name = rel
                        if info.issym() and info.linkname.startswith("/data/data/com.termux/files/usr/"):
                            # Termux links inside its own prefix by absolute path; make them relative.
                            target = info.linkname[len("/data/data/com.termux/files/usr/"):]
                            info.linkname = os.path.relpath(target, os.path.dirname(rel) or ".")
                        if info.issym() and os.path.isabs(info.linkname):
                            print(f"note: skipped {rel}, a link to {info.linkname} outside the bundle")
                            continue
                        dest = os.path.join(out, rel)
                        if os.path.lexists(dest) and not os.path.isdir(dest):
                            os.remove(dest)
                        tar.extract(info, out, set_attrs=True, numeric_owner=True, filter="fully_trusted")


if __name__ == "__main__":
    main()

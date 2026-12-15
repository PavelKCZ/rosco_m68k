#!/usr/bin/env python3
"""FIO-SAVE I2 independent checks of result images exported by test_fsave_img.

Run as: /usr/bin/python3 -I -B check_images.py MANIFEST FATCHECK REPORT

For every manifest line "tag|image|path|datafile|allowed":
- fatcheck.py (independent raw FAT parser): every ERROR code must start with
  one of the allowed comma-separated prefixes (empty = no error allowed);
- if a path and a data file are given: the file is extracted by fatcheck and
  must equal the expected serialized bytes exactly;
- fsck.fat -n (dosfstools) on the volume (the partition slice for MBR
  images): rc 0 is required when no error is allowed, except for
  non-mirrored FAT32 (fsck.fat ignores the active FAT; recorded as N/A);
  otherwise its rc and summary are recorded.
The image is deleted after a passing check (its SHA-256 is recorded).
Exit 0 only if every check passes.
"""
import hashlib
import json
import os
import subprocess
import sys


def main(manifest, fatcheck, report_path):
    failures = 0
    lines = []
    with open(manifest) as f:
        entries = [l.rstrip("\n").split("|") for l in f if l.strip()]
    for tag, image, path, data, allowed in entries:
        allow = [a for a in allowed.split(",") if a]
        js = image + ".json"
        cmd = ["/usr/bin/python3", "-I", "-B", fatcheck, image, "--json", js]
        rc = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode
        with open(js) as f:
            rep = json.load(f)
        errs = [e["code"] for e in rep.get("errors", [])]
        bad = [c for c in errs if not any(c.startswith(a) for a in allow)]
        ok = not bad and rc in (0, 1)
        content = "-"
        if path != "-" and data != "-":
            # content identity from fatcheck's own chain walk (size and SHA-256)
            with open(data, "rb") as f:
                want = f.read()
            ent = rep.get("files", {}).get(path)
            same = bool(ent) and ent.get("size") == len(want) and \
                ent.get("sha256") == hashlib.sha256(want).hexdigest()
            content = "EQUAL" if same else "DIFFERENT"
            ok = ok and same
        # fsck.fat needs the volume itself: use the partition slice for MBR images
        geo = rep.get("geometry", {})
        start = geo.get("partition_lba", 0) if geo.get("layout", "").startswith("mbr") else 0
        view = image
        if start:
            view = image + ".part"
            with open(image, "rb") as src, open(view, "wb") as dst:
                src.seek(start * 512)
                dst.write(src.read())
        fsck = subprocess.run(["/usr/sbin/fsck.fat", "-n", view], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True)
        if view != image:
            os.remove(view)
        fsck_summary = fsck.stdout.strip().splitlines()[-1] if fsck.stdout.strip() else ""
        # fsck.fat 4.2 ignores BPB_ExtFlags and always uses FAT 0, so it cannot
        # judge a non-mirrored FAT32 volume; fatcheck.py (ExtFlags-aware) decides
        if geo.get("mirroring") is False:
            fsck_summary = "N/A (fsck.fat ignores the active FAT) " + fsck_summary
        elif not allow and fsck.returncode != 0:
            ok = False
        with open(image, "rb") as f:
            digest = hashlib.sha256(f.read()).hexdigest()
        line = "%s %s fatcheck_rc=%d errors=%s content=%s fsck_rc=%d [%s] sha256=%s" % (
            "PASS" if ok else "FAIL", tag, rc, ",".join(errs) or "none", content,
            fsck.returncode, fsck_summary, digest)
        lines.append(line)
        print(line)
        if ok:
            os.remove(image)
            os.remove(js)
        else:
            failures += 1
    with open(report_path, "w") as f:
        f.write("\n".join(lines) + "\n")
        f.write("checked %d images, failures %d\n" % (len(entries), failures))
    print("checked %d images, failures %d" % (len(entries), failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3]))

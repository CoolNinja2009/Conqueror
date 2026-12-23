#!/usr/bin/env python3
"""Real file systems for ConquerorDiskWrite, on image files only. It never touches a disk.

Run it as root INSIDE a container (ntfs-3g mounts need it), with these packages: ntfs-3g dosfstools gdisk mtools e2fsprogs fdisk
attr python3, and with --device /dev/fuse --cap-add SYS_ADMIN. The writer is a build with the feature "devtools"; the script
starts it as user 1000, because it takes files only without administrator rights.

    test_disk_write.py <ConquerorDiskWrite> <work folder> [cluster size of NTFS ...]

It makes a GPT disk with NTFS (fragmented, compressed, sparse, streams, many names), FAT32, FAT16 and ext4, clones it to the same,
larger and smaller sizes, and proves each result with ntfsfix, ntfsresize, ntfsinfo, fsck.fat, e2fsck, sgdisk, sfdisk and the
SHA-256 of all files.
"""
import hashlib, json, os, random, shutil, subprocess, sys

MIB = 1 << 20
BINARY, WORK = sys.argv[1], sys.argv[2]
CLUSTERS = [int(c) for c in sys.argv[3:]] or [4096]
MNT = "/tmp/mnt"
failures = []


def run(*args, ok=(0,), **kw):
    p = subprocess.run(args, capture_output=True, text=True, errors="replace", **kw)
    if p.returncode not in ok:
        raise RuntimeError(f"{' '.join(args)}: {p.returncode}\n{p.stdout[-2000:]}{p.stderr[-2000:]}")
    return p.stdout + p.stderr


def check(what, good, detail=""):
    print(("ok   " if good else "FAIL ") + what + ("" if good else "  " + str(detail)[:1500]), flush=True)
    if not good:
        failures.append(what)


def sparse(path, size):
    with open(path, "wb") as f:
        f.truncate(size)
    os.chmod(path, 0o666)


def mount(image, write=False):
    os.makedirs(MNT, exist_ok=True)
    opts = "streams_interface=windows,compression" + ("" if write else ",ro")
    run("ntfs-3g", "-o", opts, image, MNT)


def unmount():
    run("umount", MNT)


STREAMS = ["docs/with streams.txt:Zone.Identifier", "docs/with streams.txt:big"]


def tree(root):
    out = {}
    for folder, _, names in os.walk(root):
        for n in names:
            path = os.path.join(folder, n)
            with open(path, "rb") as f:
                out[os.path.relpath(path, root)] = hashlib.file_digest(f, "sha256").hexdigest()
    return out


def ntfs_files(image):
    mount(image)
    try:
        out = tree(MNT)
        for s in STREAMS:
            with open(os.path.join(MNT, s), "rb") as f:
                out[s] = hashlib.file_digest(f, "sha256").hexdigest()
        return out
    finally:
        unmount()


def make_ntfs(path, size, cluster, seed):
    r = random.Random(seed)
    sparse(path, size)
    run("mkntfs", "-F", "-Q", "-c", str(cluster), "-p", "2048", "-H", "255", "-S", "63", path)
    mount(path, write=True)
    try:
        os.makedirs(f"{MNT}/docs")
        os.makedirs(f"{MNT}/many")
        os.makedirs(f"{MNT}/fill")
        os.makedirs(f"{MNT}/packed")
        piece = 256 * 1024
        count = int(size * 0.55) // piece
        for i in range(count):
            with open(f"{MNT}/fill/f{i:04}", "wb") as f:
                f.write(r.randbytes(piece))
        for i in range(2500 if size >= 128 * MIB else 600):
            with open(f"{MNT}/many/a file with a rather long name, so the index needs many clusters, number {i:05}", "wb") as f:
                f.write(r.randbytes(r.choice([0, 100, 600, 5000])))
        run("setfattr", "-h", "-n", "system.ntfs_attrib_be", "-v", "0x00000810", f"{MNT}/packed")
        # the low part of the volume becomes free, so the files below lie high
        for i in range(0, count // 2):
            os.remove(f"{MNT}/fill/f{i:04}")
        for i in range(12):
            with open(f"{MNT}/packed/text{i}", "wb") as f:
                f.write((f"line {i} that compresses well\n" * 20000).encode() + r.randbytes(3000))
        with open(f"{MNT}/docs/with streams.txt", "wb") as f:
            f.write(r.randbytes(9000))
        with open(f"{MNT}/{STREAMS[0]}", "wb") as f:
            f.write(b"[ZoneTransfer]\r\nZoneId=3\r\n")
        with open(f"{MNT}/{STREAMS[1]}", "wb") as f:
            f.write(r.randbytes(300000))
        with open(f"{MNT}/docs/sparse", "wb") as f:
            f.write(r.randbytes(70000))
            f.seek(4 * MIB)
            f.write(r.randbytes(70000))
        with open(f"{MNT}/docs/ümlauts and 漢字 " + "x" * 180, "wb") as f:
            f.write(r.randbytes(12345))
        # two files that grow in turns: many pieces, and an attribute list
        a, b = open(f"{MNT}/docs/frag_a", "wb", 0), open(f"{MNT}/docs/frag_b", "wb", 0)
        for _ in range(700 if size >= 128 * MIB else 200):
            for f in (a, b):
                f.write(r.randbytes(max(cluster, 4096)) if cluster <= 4096 else r.randbytes(cluster))
                os.fsync(f.fileno())
        a.close()
        b.close()
    finally:
        unmount()
    check(f"the new NTFS with clusters of {cluster} is clean", "successfully" in run("ntfsfix", "--no-action", path))


def make_source(cluster):
    big = 192 * MIB if cluster == 4096 else 96 * MIB
    ntfs = f"{WORK}/ntfs.img"
    make_ntfs(ntfs, big, cluster, cluster)
    content = f"{WORK}/content"
    shutil.rmtree(content, ignore_errors=True)
    os.makedirs(f"{content}/sub")
    r = random.Random(5)
    for i in range(40):
        with open(f"{content}/sub/file{i}", "wb") as f:
            f.write(r.randbytes(r.randrange(100, 200000)))
    sparse(f"{WORK}/fat32.img", 96 * MIB)
    run("mkfs.vfat", "-F", "32", "-s", "1", "-h", str((MIB + big) // 512), f"{WORK}/fat32.img")
    sparse(f"{WORK}/fat16.img", 32 * MIB)
    run("mkfs.vfat", "-F", "16", f"{WORK}/fat16.img")
    for bits in ("32", "16"):
        run("mcopy", "-s", "-i", f"{WORK}/fat{bits}.img", f"{content}/sub", "::/sub")
    sparse(f"{WORK}/ext4.img", 48 * MIB)
    run("mke2fs", "-q", "-F", "-t", "ext4", "-d", content, f"{WORK}/ext4.img")
    images = [ntfs, f"{WORK}/fat32.img", f"{WORK}/fat16.img", f"{WORK}/ext4.img"]
    types = ["EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"] * 3 + ["0FC63DAF-8483-4772-8E79-3D69D8477DE4"]
    disk, at, script = f"{WORK}/source.img", MIB, "label: gpt\n"
    for path, kind in zip(images, types):
        size = os.path.getsize(path)
        script += f"start={at // 512}, size={size // 512}, type={kind}\n"
        at += size
    sparse(disk, at + MIB)
    run("sfdisk", "-q", disk, input=script)
    at = MIB
    for path in images:
        run("dd", f"if={path}", f"of={disk}", "bs=1M", f"seek={at // MIB}", "conv=notrunc,sparse", "status=none")
        at += os.path.getsize(path)
    want = [ntfs_files(ntfs), tree(content), tree(content), tree(content)]
    for path in images:
        os.remove(path)
    return disk, want


def writer(request):
    """One run of the writer: the request, then the events. Its input stays open, because the end of the input is a stop."""
    p = subprocess.Popen(["setpriv", "--reuid=1000", "--regid=1000", "--clear-groups", BINARY],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    p.stdin.write(json.dumps(request) + "\n")
    p.stdin.flush()
    last = None
    for line in p.stdout:
        last = json.loads(line)
        if last["event"] in ("plan", "done", "stopped", "error"):
            break
    p.stdin.close()
    p.wait()
    return last


def disk_of(path):
    e = writer({"v": 1, "do": "identify", "path": path})
    assert e["event"] == "done", e
    return {"path": path, "expect": {"serial": e["serials"][0], **{k: e[k] for k in ("model", "size", "sector", "guid", "style", "layout")}}}


def clone(source, target, options, **more):
    request = {"v": 1, "do": "plan", "op": "clone", "source": disk_of(source), "targets": [disk_of(target)], "options": options, **more}
    plan = writer(request)
    if plan["event"] != "plan" or not plan["can_apply"]:
        return plan, plan
    request.update(do="apply", plan=plan["plan"])
    return plan, writer(request)


def partitions(disk):
    table = json.loads(run("sfdisk", "--json", disk))["partitiontable"]
    return [(p["start"] * 512, p["size"] * 512) for p in table["partitions"]]


def prove(name, disk, want):
    out = run("sgdisk", "-v", disk)
    check(f"{name}: sgdisk -v", "No problems found" in out, out)
    out = run("sfdisk", "--verify", disk)
    check(f"{name}: sfdisk --verify", "No errors detected" in out, out)
    for i, (start, length) in enumerate(partitions(disk)):
        part = f"{WORK}/part.img"
        sparse(part, length)
        run("dd", f"if={disk}", f"of={part}", "bs=1M", f"skip={start // MIB}", f"count={length // MIB}", "conv=notrunc,sparse",
            "status=none")
        if i == 0:
            out = run("ntfsfix", "--no-action", part, ok=(0, 1))
            check(f"{name}: ntfsfix --no-action", "successfully" in out, out)
            # a full consistency check of all files and of the cluster map
            out = run("ntfsresize", "--info", "--force", "--no-action", part, ok=(0, 1))
            check(f"{name}: ntfsresize --info (consistency)", "ERROR" not in out and "You might resize" in out, out)
            out = run("ntfsinfo", "-m", "-f", part, ok=(0, 1))
            check(f"{name}: ntfsinfo -m", "Volume Version" in out, out)
            have = ntfs_files(part)
            # the volume takes new files after the move
            mount(part, write=True)
            try:
                with open(f"{MNT}/after", "wb") as f:
                    f.write(os.urandom(MIB // 4))
                if os.path.exists(f"{MNT}/docs/frag_a"):
                    os.remove(f"{MNT}/docs/frag_a")
            finally:
                unmount()
            out = run("ntfsresize", "--info", "--force", "--no-action", part, ok=(0, 1))
            check(f"{name}: consistent after new writes", "ERROR" not in out and "You might resize" in out, out)
        elif i in (1, 2):
            out = run("fsck.fat", "-n", part, ok=(0, 1))
            check(f"{name}: fsck.fat -n of partition {i + 1}", out.count("\n") <= 2, out)
            shutil.rmtree(f"{WORK}/got", ignore_errors=True)
            os.makedirs(f"{WORK}/got")
            run("mcopy", "-s", "-i", part, "::/sub", f"{WORK}/got/sub")
            have = tree(f"{WORK}/got")
        else:
            out = run("e2fsck", "-fn", part, ok=(0, 4, 8))
            check(f"{name}: e2fsck -fn", "WARNING" not in out and "?" not in out, out)
            shutil.rmtree(f"{WORK}/got", ignore_errors=True)
            os.makedirs(f"{WORK}/got")
            run("debugfs", "-R", f"rdump /sub {WORK}/got", part)
            have = tree(f"{WORK}/got")
        bad = sorted(k for k in set(want[i]) | set(have) if want[i].get(k) != have.get(k))
        check(f"{name}: {len(want[i])} files of partition {i + 1} are the same", not bad, bad[:5])
        os.remove(part)


def case(name, source, want, size, options=None, **more):
    target = f"{WORK}/target.img"
    sparse(target, size)
    plan, done = clone(source, target, options or {}, **more)
    ok = done["event"] == "done" and done["checked"]
    check(f"{name}: written and checked", ok, done)
    if ok:
        print("     parts:", [(p["number"], p["length"] // MIB, p["min"] // MIB) for p in plan["parts"]], flush=True)
        prove(name, target, want)
    os.remove(target)


def one_ntfs(ntfs, size):
    """A disk with only this NTFS volume."""
    disk = f"{WORK}/one.img"
    sparse(disk, size + 2 * MIB)
    run("sfdisk", "-q", disk, input=f"label: gpt\nstart=2048, size={size // 512}, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n")
    run("dd", f"if={ntfs}", f"of={disk}", "bs=1M", "seek=1", "conv=notrunc,sparse", "status=none")
    return disk


def shrunk(name, disk, length, refused=None):
    """Clones the one partition into a partition of `length` bytes."""
    target = f"{WORK}/target.img"
    sparse(target, length + 2 * MIB)
    plan, done = clone(disk, target, {}, parts=[{"from": 1, "start": MIB, "length": length}])
    if refused:
        details = " ".join(c["detail"] for c in plan.get("checks", []) if c["status"] == "fail")
        check(f"{name}: refused", plan.get("can_apply") is False and refused in details, plan)
        with open(target, "rb") as f:
            check(f"{name}: nothing was written", not any(f.read()))
    else:
        check(f"{name}: written and checked", done["event"] == "done" and done["checked"], done)
    os.remove(target)
    return plan


def high_mft():
    """A volume whose $MFT grows at its end, so the MFT itself has to move."""
    size, piece = 128 * MIB, MIB
    ntfs = f"{WORK}/ntfs.img"
    sparse(ntfs, size)
    run("mkntfs", "-F", "-Q", "-c", "4096", "-p", "2048", "-H", "255", "-S", "63", ntfs)
    mount(ntfs, write=True)
    try:
        os.makedirs(f"{MNT}/docs")
        files = 0
        while shutil.disk_usage(MNT).free > 3 * MIB:
            with open(f"{MNT}/fill{files:04}", "wb") as f:
                f.write(os.urandom(min(piece, shutil.disk_usage(MNT).free - 2 * MIB)))
            files += 1
        for i in range(files - 12, files):
            os.remove(f"{MNT}/fill{i:04}")
        for i in range(9000):
            open(f"{MNT}/docs/empty {i:05}", "wb").close()
        for i in range(0, files - 40):
            os.remove(f"{MNT}/fill{i:04}")
        for i in range(2):
            with open(f"{MNT}/docs/{'with streams.txt' if i == 0 else 'sparse'}", "wb") as f:
                f.write(os.urandom(5000))
        for s in STREAMS:
            with open(f"{MNT}/{s}", "wb") as f:
                f.write(os.urandom(100))
    finally:
        unmount()
    print("    ", run("ntfsinfo", "-i", "0", "-v", "-f", ntfs, ok=(0, 1)).strip().splitlines()[-1], "of the $MFT")
    want = [ntfs_files(ntfs)]
    disk = one_ntfs(ntfs, size)
    plan = shrunk("high MFT, a probe", disk, size)
    length = -(-plan["parts"][0]["min"] // MIB) * MIB
    print("     the MFT volume becomes", length // MIB, "of", size // MIB, "MiB")
    case("the MFT moves", disk, want, length + 2 * MIB, parts=[{"from": 1, "start": MIB, "length": length}])

    # a volume that was not closed well, and one with a hibernated system
    dirty = f"{WORK}/dirty.img"
    shutil.copy(ntfs, dirty)
    run("ntfsfix", dirty)
    shrunk("a dirty volume", one_ntfs(dirty, size), length, refused="chkdsk")
    mount(ntfs, write=True)
    with open(f"{MNT}/hiberfil.sys", "wb") as f:
        f.write(b"hibr" + bytes(8000))
    unmount()
    shrunk("a hibernated volume", one_ntfs(ntfs, size), length, refused="hibernated")
    for path in (ntfs, dirty, f"{WORK}/one.img"):
        os.remove(path)


os.makedirs(WORK, exist_ok=True)
os.chmod(WORK, 0o777)
high_mft()
for cluster in CLUSTERS:
    print(f"== NTFS clusters of {cluster}", flush=True)
    source, want = make_source(cluster)
    with open(source, "rb") as f:
        before = hashlib.file_digest(f, "sha256").hexdigest()
    size = os.path.getsize(source)
    case(f"{cluster} same size", source, want, size)
    case(f"{cluster} larger, all blocks, new IDs, grow", source, want, size * 3 // 2 // MIB * MIB, {"mode": "all", "new_ids": True}, grow=1)
    sparse(f"{WORK}/probe.img", size)
    plan, _ = writer({"v": 1, "do": "plan", "op": "clone", "source": disk_of(source),
                      "targets": [disk_of(f"{WORK}/probe.img")]}), None
    mins = [p["min"] for p in plan["parts"]]
    os.remove(f"{WORK}/probe.img")
    lengths = [p["length"] for p in plan["parts"]]
    print("     smallest:", [m // MIB for m in mins], "of", [n // MIB for n in lengths], flush=True)

    def chosen(first):
        parts, at = [], MIB
        for i, length in enumerate([first] + lengths[1:]):
            parts.append({"from": i + 1, "start": at, "length": length})
            at += length
        return parts, at + MIB

    smallest = -(-mins[0] // MIB) * MIB
    for name, first in [("NTFS to its smallest size", smallest),
                        ("NTFS a fifth smaller", max(smallest, lengths[0] * 4 // 5 // MIB * MIB))]:
        parts, need = chosen(first)
        case(f"{cluster} {name}", source, want, need, {"new_ids": True}, parts=parts)
    parts, need = chosen(lengths[0])
    parts[1]["length"] = 40 * MIB
    case(f"{cluster} FAT32 smaller", source, want, need, parts=parts)
    case(f"{cluster} smaller disk, automatic", source, want, size - (lengths[0] - mins[0]) // MIB * MIB + 4 * MIB)
    with open(source, "rb") as f:
        check(f"{cluster}: the source did not change", hashlib.file_digest(f, "sha256").hexdigest() == before)
    os.remove(source)
print(f"{len(failures)} failures", failures)
sys.exit(1 if failures else 0)

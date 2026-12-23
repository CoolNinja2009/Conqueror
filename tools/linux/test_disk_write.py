#!/usr/bin/env python3
"""Real file systems for ConquerorDiskWrite, on image files only. It never touches a disk.

Run it as root INSIDE a container (ntfs-3g mounts need it), with these packages: ntfs-3g dosfstools gdisk mtools e2fsprogs fdisk
attr python3, and with --device /dev/fuse --cap-add SYS_ADMIN. The writer is a build with the feature "devtools"; the script
starts it as user 1000, because it takes files only without administrator rights.

    test_disk_write.py <ConquerorDiskWrite> <work folder> [cluster size of NTFS ...]

It makes a GPT disk with NTFS (fragmented, compressed, sparse, streams, many names), FAT32, FAT16 and ext4, clones it to the same,
larger and smaller sizes, and proves each result with ntfsfix, ntfsresize, ntfsinfo, fsck.fat, e2fsck, sgdisk, sfdisk and the
SHA-256 of all files.

    test_disk_write.py <ConquerorDiskWrite> <work folder> --changes

With --changes it tests only the operations without a source (edit, serial, clear, layout, format_fat32). They need no root and no mount:
dosfstools, e2fsprogs, util-linux and ntfs-3g (its programs) are enough. sgdisk, parted and 7z are used when they are there. The
work folder needs about 700 MB.
"""
import hashlib, json, os, random, shutil, subprocess, sys

MIB = 1 << 20
BINARY, WORK = sys.argv[1], sys.argv[2]
ONLY_CHANGES = "--changes" in sys.argv
CLUSTERS = [int(c) for c in sys.argv[3:] if c != "--changes"] or [4096]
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
    user = ["setpriv", "--reuid=1000", "--regid=1000", "--clear-groups"] if os.geteuid() == 0 else []
    p = subprocess.Popen([*user, BINARY],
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
    return [(p["start"] * 512, p["size"] * 512) for p in table["partitions"] if p["type"] != "5"]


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


def sha(path, start=0, length=None):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        f.seek(start)
        left = os.path.getsize(path) - start if length is None else length
        while left > 0:
            block = f.read(min(left, MIB))
            if not block:
                break
            h.update(block)
            left -= len(block)
    return h.hexdigest()


def act(op, source, target, **more):
    """One op other than clone: plan, then apply."""
    request = {"v": 1, "do": "plan", "op": op, "source": source, "targets": [disk_of(target)], **more}
    plan = writer(request)
    if op != "compare" and (plan["event"] != "plan" or not plan["can_apply"]):
        return plan
    request.update(do="apply", plan=plan.get("plan", ""))
    return writer(request)


def part_of(disk, index, out):
    start, length = partitions(disk)[index]
    sparse(out, length)
    run("dd", f"if={disk}", f"of={out}", "bs=1M", f"skip={start // MIB}", f"count={length // MIB}", "conv=notrunc,sparse", "status=none")
    return out


def ext4_is_good(name, disk, index, want):
    part = part_of(disk, index, f"{WORK}/part.img")
    out = run("e2fsck", "-fn", part, ok=(0, 4, 8))
    check(f"{name}: e2fsck -fn", "WARNING" not in out and "?" not in out, out)
    shutil.rmtree(f"{WORK}/got", ignore_errors=True)
    os.makedirs(f"{WORK}/got")
    run("debugfs", "-R", f"rdump /sub {WORK}/got", part)
    check(f"{name}: the files are the same", tree(f"{WORK}/got") == want)
    os.remove(part)


def other_ops(source, want):
    size = os.path.getsize(source)
    target = f"{WORK}/target.img"

    sparse(target, size)
    done = act("restore", {"image": {"path": source}}, target)
    check("restore from a raw image: written and checked", done["event"] == "done" and done["checked"], done)
    prove("restore", target, want)
    done = act("compare", disk_of(source), target)
    check("compare after restore: no difference", done.get("different") == 0, done)
    with open(target, "r+b") as f:
        f.seek(partitions(target)[3][0] + 5000)
        f.write(b"changed!")
    done = act("compare", disk_of(source), target)
    check("compare finds a changed block", done.get("different", 0) > 0, done)
    done = act("restore", {"image": {"path": source}}, target, options={"delta": True})
    check("restore with delta writes only little", done["event"] == "done" and done["written"] < 8 * MIB, done)
    check("restore with delta: the disk is as before", act("compare", disk_of(source), target).get("different") == 0)
    os.remove(target)

    # one partition into the free space of a disk, then over it again
    ext = partitions(source)[3][1]
    for op, from_ in (("clone_part", None), ("restore_part", {"image": {"path": source}})):
        sparse(target, 160 * MIB)
        run("sfdisk", "-q", target, input="label: gpt\nstart=2048, size=32768\n")
        with open(target, "r+b") as f:
            f.seek(MIB)
            f.write(os.urandom(16 * MIB))
        kept = sha(target, MIB, 16 * MIB)
        parts = [{"from": 4, "start": 32 * MIB, "length": ext + 8 * MIB}]
        done = act(op, from_ or disk_of(source), target, parts=parts)
        check(f"{op} into free space: written and checked", done["event"] == "done" and done["checked"], done)
        out = run("sgdisk", "-v", target)
        check(f"{op}: sgdisk -v", "No problems found" in out, out)
        check(f"{op}: the other partition did not change", sha(target, MIB, 16 * MIB) == kept and len(partitions(target)) == 2)
        ext4_is_good(op, target, 1, want[3])
        done = act(op, from_ or disk_of(source), target, parts=parts)
        check(f"{op} over the same partition", done["event"] == "done" and len(partitions(target)) == 2, done)
        os.remove(target)

    # the table of a disk, saved as the writer saves it, onto a larger disk
    areas = []
    with open(source, "rb") as f:
        for at, length in ((0, 512), (512, 512), (1024, 128 * 128), (size - 512 - 128 * 128, 128 * 128), (size - 512, 512)):
            f.seek(at)
            areas.append({"offset": at, "data": f.read(length).hex()})
    sparse(target, size + 16 * MIB)
    done = act("table_write", {"table": {"v": 1, "sector": 512, "size": size, "areas": areas}}, target)
    check("table_write: done", done["event"] == "done", done)
    out = run("sgdisk", "-v", target)
    check("table_write onto a larger disk: sgdisk -v", "No problems found" in out, out)
    check("table_write: the same partitions", partitions(target) == partitions(source))
    os.remove(target)

    # MBR with logical partitions
    disk = f"{WORK}/mbr.img"
    sparse(disk, 128 * MIB)
    run("sfdisk", "-q", disk, input="label: dos\nstart=2048, size=40960, type=83\nstart=43008, type=5\n"
                                    "start=45056, size=98304, type=83\nstart=145408, size=65536, type=c\n")
    spots = partitions(disk)
    content = f"{WORK}/content"
    for i, (start, length) in enumerate(spots):
        image = f"{WORK}/fs.img"
        sparse(image, length)
        if i < 2:
            run("mke2fs", "-q", "-F", "-t", "ext4", "-d", content, image)
        else:
            run("mkfs.vfat", "-F", "16", image)
        run("dd", f"if={image}", f"of={disk}", "bs=1M", f"seek={start // MIB}", "conv=notrunc,sparse", "status=none")
        os.remove(image)
    sparse(target, 160 * MIB)
    plan, done = clone(disk, target, {})
    check("MBR with logical partitions: written and checked", done["event"] == "done" and done["checked"], done)
    out = run("sfdisk", "--verify", target)
    check("MBR: sfdisk --verify", "No errors detected" in out, out)
    check("MBR: the same partitions", partitions(target) == partitions(disk), (partitions(target), partitions(disk)))
    for i in (0, 1):
        ext4_is_good(f"MBR partition {i + 1}", target, i, tree(content))
    part = part_of(target, 2, f"{WORK}/part.img")
    out = run("fsck.fat", "-n", part, ok=(0, 1))
    check("MBR logical FAT: fsck.fat -n", out.count("\n") <= 2, out)
    for path in (part, target, disk):
        os.remove(path)


def layout_hash(path, sector):
    """The `layout` of `expect` for a blank disk or a GPT with 128 entries: `identify` reads a file only with sectors of 512 bytes."""
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        def read(at, n):
            f.seek(at)
            return f.read(n)
        ranges = {(0, sector), (sector, sector), (size - sector, sector)}
        gpt = read(sector, 8) == b"EFI PART"
        if gpt:
            ranges |= {(2 * sector, 16384), (size - sector - 16384, 16384)}
        h = hashlib.sha256()
        for at, n in sorted(ranges):
            h.update(at.to_bytes(8, "little") + n.to_bytes(8, "little") + read(at, n))
        g = read(sector + 56, 16) if gpt else None
    guid = g and "-".join([g[3::-1].hex(), g[5:3:-1].hex(), g[7:5:-1].hex(), g[8:10].hex(), g[10:].hex()])
    return {"path": path, "expect": {"serial": os.path.basename(path), "model": "file", "size": size, "sector": sector, "guid": guid,
                                     "style": "gpt" if gpt else "blank", "layout": h.hexdigest()}}


def change(op, disk, sector=512, **more):
    """One operation without a source: plan, then apply. The result: the last event."""
    paths = disk if isinstance(disk, list) else [disk]
    targets = [layout_hash(p, sector) if sector != 512 else disk_of(p) for p in paths]
    request = {"v": 1, "do": "plan", "op": op, "targets": targets, **more}
    plan = writer(request)
    if plan["event"] != "plan" or not plan["can_apply"]:
        return plan
    request.update(do="apply", plan=plan["plan"])
    return writer(request)


def refused(answer):
    return [c["id"] for c in answer.get("checks", []) if c["status"] == "fail"]


def extract(disk, start, length, out):
    """A partition as a file. Only the places with data are copied, so a disk of 2 TB takes a moment."""
    with open(disk, "rb") as f, open(out, "wb") as t:
        t.truncate(length)
        at = start
        while at < start + length:
            try:
                at = os.lseek(f.fileno(), at, os.SEEK_DATA)
            except OSError:
                break
            end = min(os.lseek(f.fileno(), at, os.SEEK_HOLE), start + length)
            while at < end:
                block = os.pread(f.fileno(), min(end - at, 16 * MIB), at)
                if block.count(0) != len(block):
                    os.pwrite(t.fileno(), block, at - start)
                at += len(block)
    return out


def tables_good(name, disk, sector=512):
    out = run("sfdisk", "--sector-size", str(sector), "--verify", disk)
    check(f"{name}: sfdisk --verify", "No errors detected" in out, out)
    if sector == 512:
        for tool, args, want in (("sgdisk", ("-v",), "No problems found"), ("parted", ("-s", "-m"), "")):
            if shutil.which(tool):
                out = run(tool, *args, disk, *(("unit", "s", "print") if tool == "parted" else ()))
                check(f"{name}: {tool}", want in out and "rror" not in out and "arning" not in out, out)
    return json.loads(run("sfdisk", "--sector-size", str(sector), "--json", disk))["partitiontable"]


def fat_good(name, disk, start, length, label):
    part = extract(disk, start, length, f"{WORK}/part.img")
    # its result is not 0 when it finds something to repair
    p = subprocess.run(["fsck.fat", "-n", "-v", part], capture_output=True, text=True, errors="replace")
    out = p.stdout + p.stderr
    check(f"{name}: fsck.fat -n", p.returncode == 0, out)
    print("     " + "; ".join(x.strip() for x in out.splitlines() if "bytes per cluster" in x or "clusters" in x and "/" in x), flush=True)
    seen = run("blkid", "-p", "-o", "export", part)
    check(f"{name}: blkid", "TYPE=vfat" in seen and "VERSION=FAT32" in seen and (f"LABEL={label}" in seen.replace("\\ ", " ") if label else "LABEL=" not in seen), seen)
    if shutil.which("7z") and length < 1 << 32:
        out = run("7z", "l", "-tFAT", part)
        check(f"{name}: 7z reads it", "Errors" not in out and "File System = FAT32" in out, out)
    os.remove(part)


def uuid_of(part):
    return run("blkid", "-p", "-o", "value", "-s", "UUID", part).strip()


def changes():
    disk, part = f"{WORK}/change.img", f"{WORK}/part.img"
    basic, linux, efi = "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", "0FC63DAF-8483-4772-8E79-3D69D8477DE4", "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"

    print("== edit", flush=True)
    sparse(disk, 64 * MIB)
    run("sfdisk", "-q", disk, input=f"label: gpt\nstart=2048, size=20480, type={basic}, name=one\nstart=24576, size=40960, type={linux}, name=two\nstart=65536, size=32768, type={basic}\n")
    guid = "11223344-5566-4788-99AA-BBCCDDEEFF00"
    before = tables_good("a GPT of sfdisk", disk)["partitions"]
    done = change("edit", disk, edits=[{"number": 2, "type": efi.lower(), "name": "Daten \u00fc", "guid": guid.lower(), "attributes": {"set": ["required", "legacy_boot"]}}, {"number": 3, "hidden": True, "guid": "new"}])
    check("edit of a GPT: written and checked", done["event"] == "done" and done["checked"], done)
    after = tables_good("edit of a GPT", disk)["partitions"]
    two, three = after[1], after[2]
    check("edit: sfdisk reads the new values", (two["type"], two["name"], two["uuid"]) == (efi, "Daten \u00fc", guid) and "RequiredPartition" in two["attrs"] and "LegacyBIOSBootable" in two["attrs"], two)
    check("edit: hidden and no letter", three["attrs"] == "GUID:62,63" and three["uuid"] != before[2]["uuid"], three)
    check("edit: the other partition is the same", after[0] == before[0] and [p["start"] for p in after] == [p["start"] for p in before])
    sparse(disk, 64 * MIB)
    run("sfdisk", "-q", disk, input="label: dos\nstart=2048, size=20480, type=7, bootable\nstart=22528, type=5\nstart=24576, size=20480, type=83\nstart=47104, size=20480, type=c\n")
    done = change("edit", disk, edits=[{"number": 1, "active": False, "hidden": True}, {"number": 5, "type": "0x8e"}, {"number": 6, "hidden": True}])
    check("edit of an MBR: written and checked", done["event"] == "done" and done["checked"], done)
    after = tables_good("edit of an MBR", disk)["partitions"]
    check("edit: the types of the MBR", [p["type"] for p in after] == ["17", "5", "8e", "1c"] and "bootable" not in after[0], after)

    print("== serial", flush=True)
    kinds = [("fat32", ["mkfs.vfat", "-F", "32"], "11223344", "1122-3344"), ("fat16", ["mkfs.vfat", "-F", "16"], "AABBCCDD", "AABB-CCDD"),
             ("ntfs", ["mkntfs", "-F", "-Q", "-p", "2048", "-H", "255", "-S", "63"], "0123456789ABCDEF", "0123456789ABCDEF")]
    exts = [("ext2", ["-t", "ext2"]), ("ext2 with 1 KiB blocks", ["-t", "ext2", "-b", "1024"]), ("ext3", ["-t", "ext3"]),
            ("ext4 with a seed", ["-t", "ext4", "-O", "metadata_csum_seed"]), ("ext4 with a seed and 1 KiB blocks", ["-t", "ext4", "-b", "1024", "-O", "metadata_csum_seed"]),
            ("ext4 without checksums", ["-t", "ext4", "-O", "^metadata_csum,^uninit_bg"]), ("ext4 with two copies", ["-t", "ext4", "-O", "sparse_super2,metadata_csum_seed,^resize_inode"]),
            ("ext4 with bigalloc", ["-t", "ext4", "-b", "1024", "-C", "4096", "-O", "bigalloc,metadata_csum_seed"])]
    content = f"{WORK}/content"
    shutil.rmtree(content, ignore_errors=True)
    os.makedirs(f"{content}/sub")
    for i in range(20):
        with open(f"{content}/sub/file{i}", "wb") as f:
            f.write(random.Random(i).randbytes(20000 + i))
    kinds += [(n, ["mke2fs", "-q", "-F", "-d", content, *a], guid, guid.lower()) for n, a in exts]
    for name, make, serial, want in kinds:
        size = 32 * MIB if name == "fat16" else 600 * MIB
        sparse(part, size)
        run(*make, part)
        sparse(disk, size + 2 * MIB)
        run("sfdisk", "-q", disk, input=f"label: gpt\nstart=2048, size={size // 512}, type={basic}\n")
        with open(part, "rb") as f, open(disk, "r+b") as t:
            at = 0
            while at < size:
                try:
                    at = os.lseek(f.fileno(), at, os.SEEK_DATA)
                except OSError:
                    break
                end = os.lseek(f.fileno(), at, os.SEEK_HOLE)
                os.pwrite(t.fileno(), os.pread(f.fileno(), end - at, at), MIB + at)
                at = end
        for value in ("new", serial):
            done = change("serial", disk, number=1, serial=value)
            check(f"serial of {name}, {value}: written and checked", done["event"] == "done" and done["checked"], done)
            extract(disk, MIB, size, part)
            seen = uuid_of(part)
            check(f"serial of {name}, {value}: blkid", seen == want if value != "new" else seen not in ("", want), seen)
            if name.startswith("fat"):
                out = run("fsck.fat", "-n", part, ok=(0, 1))
                check(f"serial of {name}: fsck.fat -n", out.count("\n") <= 2, out)
            elif name == "ntfs":
                out = run("ntfsresize", "--info", "--force", "--no-action", part, ok=(0, 1))
                check("serial of ntfs: ntfsresize --info (consistency)", "ERROR" not in out and "You might resize" in out, out)
                out = run("ntfsfix", "--no-action", part, ok=(0, 1))
                check("serial of ntfs: ntfsfix --no-action", "successfully" in out, out)
                with open(part, "rb") as f:
                    first = f.read(512)
                    f.seek((int.from_bytes(first[40:48], "little")) * 512)
                    check("serial of ntfs: both boot sectors are the same", f.read(512) == first)
            else:
                out = run("e2fsck", "-fn", part, ok=(0, 4, 8))
                check(f"serial of {name}: e2fsck -fn", "WARNING" not in out and "?" not in out, out)
                info = run("dumpe2fs", part)
                bs = int(next(x for x in info.splitlines() if x.startswith("Block size")).split()[-1])
                copies = [x.split("superblock at ")[1].split(",")[0] for x in info.splitlines() if "Backup superblock at" in x]
                good = [seen in run("dumpe2fs", "-h", "-o", f"superblock={c}", "-o", f"blocksize={bs}", part) for c in copies]
                check(f"serial of {name}: {len(copies)} copies of the superblock", copies and all(good), good)
        run("rm", part)
    for name, args, want in (("ext4 with checksums and no seed", ["-t", "ext4", "-O", "metadata_csum,^metadata_csum_seed"], ["uuid_sums"]), ("ext4 with uninit_bg", ["-t", "ext4", "-O", "^metadata_csum,uninit_bg"], ["uuid_sums"])):
        sparse(part, 64 * MIB)
        run("mke2fs", "-q", "-F", *args, part)
        before = sha(part)
        done = change("serial", part, number=0, serial="new")
        check(f"serial of {name}: refused", refused(done) == want and sha(part) == before, done)
    sparse(part, 64 * MIB)
    run("mke2fs", "-q", "-F", "-t", "ext4", "-O", "metadata_csum_seed", part)
    done = change("serial", part, number=0, serial=guid)
    check("serial of a volume without a table", done["event"] == "done" and uuid_of(part) == guid.lower(), done)
    run("tune2fs", "-U", "random", part)
    check("tune2fs works after it", uuid_of(part) != guid.lower() and "?" not in run("e2fsck", "-fn", part))
    os.remove(part)

    print("== format_fat32", flush=True)
    for size, cluster, label in ((36 * MIB, 0, "small"), (200 * MIB, 0, ""), (300 * MIB, 0, "usb stick"), (300 * MIB, 512, "x"), (5 << 30, 65536, "BIG"), (40 << 30, 0, "forty"), (1 << 40, 0, "one tb"),
                                 ((2 << 40), 65536, "TWO TB")):
        sparse(disk, size + 2 * MIB)
        run("sfdisk", "-q", disk, input=f"label: gpt\nstart=2048, size={size // 512}, type={linux}\n")
        done = change("format_fat32", disk, number=1, label=label, cluster=cluster)
        name = f"FAT32 of {size // MIB} MiB, clusters {cluster}"
        check(f"{name}: written and checked", done["event"] == "done" and done["checked"], done)
        check(f"{name}: the type of the partition", tables_good(name, disk)["partitions"][0]["type"] == basic)
        fat_good(name, disk, MIB, size, label.upper())
    sparse(disk, 40 * MIB)
    with open(disk, "r+b") as f:
        f.write(random.Random(1).randbytes(40 * MIB))
    run("sfdisk", "-q", "--wipe=never", disk, input="label: dos\nstart=2048, size=77824, type=83\n")
    done = change("format_fat32", disk, number=1, label="full", full=True)
    check("FAT32 over old data, full, MBR: written and checked", done["event"] == "done" and done["checked"], done)
    check("FAT32 on MBR: the type", tables_good("FAT32 on MBR", disk)["partitions"][0]["type"] == "c")
    fat_good("FAT32 on MBR", disk, MIB, 38 * MIB, "FULL")

    print("== layout and clear", flush=True)
    parts = [{"size": 270 * MIB, "type": "efi", "name": "EFI", "fs": "fat32", "label": "efi"}, {"size": 16 * MIB, "type": "msr"}, {"share": 50, "type": "data", "fs": "fat32"}, {"type": "linux", "name": "root"}]
    for sector in (512, 4096):
        disks = [f"{WORK}/stick{i}.img" for i in range(3)]
        for i, d in enumerate(disks):
            sparse(d, (1000 + 100 * i) * MIB)
        done = change("layout", disks, sector=sector, style="gpt", parts=parts)
        check(f"layout on three disks, sectors of {sector}: written and checked", done["event"] == "done" and done["checked"], done)
        ids = []
        for i, d in enumerate(disks):
            name = f"layout, sectors of {sector}, disk {i}"
            t = tables_good(name, d, sector)
            ids.append(t["id"])
            have = [(p["start"] * sector // MIB, p["size"] * sector // MIB) for p in t["partitions"]]
            left = 1000 + 100 * i - 2 - 286
            check(f"{name}: the places", have == [(1, 270), (271, 16), (287, left // 2), (287 + left // 2, left - left // 2)], have)
            fat_good(f"{name}, EFI", d, MIB, 270 * MIB, "EFI")
            if left // 2 > 300 or sector == 512:
                fat_good(f"{name}, data", d, 287 * MIB, left // 2 * MIB, "")
        check("each disk has its own ID", len(set(ids)) == 3)
        for d in disks[1:]:
            os.remove(d)
        if sector == 512:
            areas = []
            size = os.path.getsize(disks[0])
            with open(disks[0], "rb") as f:
                for at, length in ((0, 512), (512, 512), (1024, 128 * 128), (size - 512 - 128 * 128, 128 * 128), (size - 512, 512)):
                    f.seek(at)
                    areas.append({"offset": at, "data": f.read(length).hex()})
            saved = {"v": 1, "sector": 512, "size": size, "areas": areas}
            for mib, s in ((2000, 512), (500, 512), (600, 4096)):
                sparse(disk, mib * MIB)
                done = change("layout", disk, sector=s, from_table=saved)
                name = f"a saved layout on {mib} MiB, sectors of {s}"
                check(f"{name}: written and checked", done["event"] == "done" and done["checked"], done)
                t = tables_good(name, disk, s)["partitions"]
                print("     MiB:", [p["size"] * s // MIB for p in t], flush=True)
                check(f"{name}: names and types", [(p["type"], p.get("name")) for p in t] == [(efi, "EFI"), ("E3C9E316-0B5C-4DB8-817D-F92DF00215AE", None), (basic, None), (linux, "root")], t)
        done = change("clear", disks[0], sector=sector, style="none")
        out = run("wipefs", "-n", disks[0]) + run("blkid", "-p", disks[0], ok=(0, 2))
        check(f"clear, sectors of {sector}: nothing is left", done["event"] == "done" and not out.strip(), (done, out))
        done = change("clear", disks[0], sector=sector, style="gpt")
        t = tables_good("clear with a new GPT", disks[0], sector)
        check("clear with a new GPT", done["event"] == "done" and t["label"] == "gpt" and not t.get("partitions"), t)
        os.remove(disks[0])
    done = change("clear", disk, style="mbr")
    check("clear with a new MBR", done["event"] == "done" and tables_good("clear with a new MBR", disk)["label"] == "dos", done)
    os.remove(disk)


os.makedirs(WORK, exist_ok=True)
os.chmod(WORK, 0o777)
print("not here, so not used:", [t for t in ("sgdisk", "parted", "7z") if not shutil.which(t)], flush=True)
changes()
if ONLY_CHANGES:
    print(f"{len(failures)} failures", failures)
    sys.exit(1 if failures else 0)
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
    if cluster == CLUSTERS[0]:
        other_ops(source, want)
    os.remove(source)
print(f"{len(failures)} failures", failures)
sys.exit(1 if failures else 0)

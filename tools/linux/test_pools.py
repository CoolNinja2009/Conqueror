#!/usr/bin/env python3
"""RAID, LVM, Btrfs and folders of ConquerorDiskWrite with the real programs of Linux.

    test_pools.py <ConquerorDiskWrite>

It erases the disks with the serial numbers POOL1 to POOL4. It starts only as root, only in the guest of pools_guest.sh (the root disk has
the serial number POOLROOT), so no disk of a real PC is in its reach.
"""
import hashlib, json, os, subprocess, sys, time

GOOD = BAD = 0


def sh(*a, ok=True):
    r = subprocess.run(a, capture_output=True, text=True)
    if ok and r.returncode:
        raise SystemExit(f"{a}: {r.returncode} {r.stderr}")
    return r.stdout.strip()


def is_(text, value, more=""):
    global GOOD, BAD
    GOOD, BAD = GOOD + bool(value), BAD + (not value)
    print(("ok    " if value else "FAIL  ") + text, "" if value else more, flush=True)
    return value


def serial(name):
    try:
        return open(f"/sys/block/{name}/serial").read().strip()
    except OSError:
        return ""


class Session:
    def __init__(self, exe):
        self.p = subprocess.Popen([exe, "session"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.id = 0
        assert json.loads(self.p.stdout.readline())["event"] == "ready"

    def ask(self, op, args=None):
        self.id += 1
        self.p.stdin.write(json.dumps({"v": 1, "id": self.id, "req": "read", "op": op, "args": args}) + "\n")
        self.p.stdin.flush()
        rows = []
        while True:
            e = json.loads(self.p.stdout.readline())
            if e["event"] == "row":
                rows.append(e)
            elif e["event"] != "progress":
                return rows, e

    def plan(self, **args):
        return self.ask("pool_plan", args)[1]

    def do(self, text, **args):
        p = self.plan(**args)
        if not is_(f"{text}: the plan", p.get("can_apply"), p):
            return p
        e = self.ask("pool_apply", {"pool": p["pool"]})[1]
        is_(text, e["event"] == "done", e)
        sh("udevadm", "settle", ok=False)
        return e

    def no(self, text, want, **args):
        p = self.plan(**args)
        ids = [c["id"] for c in p.get("checks", []) if c["status"] == "fail"] or [p.get("code")]
        is_(text, want in ids and not p.get("can_apply"), p)

    def state(self, kind):
        rows, end = self.ask("pool_state")
        is_("no problem in the state", end["event"] == "done" and not end["problems"], end) if end.get("problems") or end["event"] != "done" else None
        return [r for r in rows if r["kind"] == kind]

    def wait(self, text, kind, test, seconds=300):
        end = time.time() + seconds
        while time.time() < end:
            rows = self.state(kind)
            if rows and test(rows):
                return is_(text, True)
            time.sleep(2)
        return is_(text, False, rows)


def main():
    exe = sys.argv[1]
    names = {serial(n): n for n in os.listdir("/sys/block")}
    if os.geteuid() or "POOLROOT" not in names or not all(f"POOL{i}" in names for i in range(1, 5)):
        raise SystemExit("STOP: this is not the guest of pools_guest.sh")
    d = [names[f"POOL{i}"] for i in range(1, 5)]

    def disk(name, part=None):
        r = subprocess.run([exe], input=json.dumps({"v": 1, "do": "identify", "path": f"/dev/{name}"}) + "\n", capture_output=True, text=True)
        i = json.loads(r.stdout.splitlines()[-1])
        o = {"path": f"/dev/{name}", "serial": i["serials"][0], "model": i["model"], "size": i["size"], "guid": i["guid"], "style": i["style"]}
        if part:
            n = lambda k: int(open(f"/sys/block/{name}/{part}/{k}").read())
            return {"disk": o, "part": {"number": n("partition"), "start": n("start") * 512, "length": n("size") * 512}}
        return {"disk": o, "part": None}

    s = Session(exe)
    big = os.urandom(20 << 20)
    want = hashlib.sha256(big).hexdigest()

    def put(p):
        with open(p, "wb") as f:
            f.write(big)
            f.flush()
            os.fsync(f.fileno())

    def same(text, p):
        sh("sysctl", "-q", "vm.drop_caches=3")
        is_(text, os.path.exists(p) and hashlib.sha256(open(p, "rb").read()).hexdigest() == want)

    print("---- refusals")
    s.no("the disk of the system stays", "check", op="vg_create", name="bad", members=[disk(names["POOLROOT"])])

    print("---- RAID")
    s.do("a RAID 1 with ext4", op="md_create", name="films", level=1, fs="ext4", members=[disk(d[0]), disk(d[1])])
    a = s.state("md")
    if is_("one RAID in the state", len(a) == 1 and a[0]["name"] == "films" and a[0]["level"] == "raid1" and a[0]["uuid"], a):
        a = a[0]
        os.makedirs("/mnt/a b", exist_ok=True)
        sh("mount", f"/dev/{a['dev']}", "/mnt/a b")
        put("/mnt/a b/x")
        s.no("no disk goes while it copies", "last", op="md_fail", array=a["uuid"], device=d[1], slot="1") if s.state("md")[0]["action"] not in ("idle", "") else None
        s.wait("the first copy ends", "md", lambda r: r[0]["action"] == "idle" and not r[0]["degraded"])
        s.no("a disk of a RAID stays", "in_use", op="vg_create", name="bad", members=[disk(d[0])])
        s.do("mark a disk as failed", op="md_fail", array=a["uuid"], device=d[1], slot="1")
        s.wait("one disk is missing", "md", lambda r: r[0]["degraded"] == 1)
        m = [p for p in s.state("md")[0]["members"] if p["dev"] == d[1]]
        is_("the failed disk shows", m and "faulty" in m[0]["state"], m)
        s.no("the last disk stays", "last", op="md_fail", array=a["uuid"], device=d[0], slot="0")
        s.do("remove the failed disk", op="md_remove", array=a["uuid"], device=d[1], slot=m[0]["slot"])
        s.do("a new disk", op="md_add", array=a["uuid"], members=[disk(d[2])])
        s.wait("the RAID is complete again", "md", lambda r: r[0]["degraded"] == 0 and r[0]["action"] == "idle")
        same("the file is good after all of it", "/mnt/a b/x")
        sh("umount", "/mnt/a b")
        print("---- a folder")
        before = open("/etc/fstab").read()
        s.do("the RAID in a folder", op="folder_add", array=a["uuid"], folder="/mnt/a b")
        same("the file is in the folder", "/mnt/a b/x")
        is_("the table has the line", "/mnt/a\\040b ext4" in open("/etc/fstab").read(), open("/etc/fstab").read())
        is_("findmnt agrees with the table", subprocess.run(["findmnt", "--verify"], capture_output=True).returncode == 0, sh("findmnt", "--verify", ok=False))
        f = s.state("folder")
        is_("the folder shows", f and f[0]["mounted"] and f[0]["here"], f)
        s.do("back", op="folder_remove", folder="/mnt/a b", uuid=f[0]["uuid"])
        is_("the table is as before", open("/etc/fstab").read() == before)
        is_("the folder is empty", not os.listdir("/mnt/a b"))
        sh("mdadm", "--stop", f"/dev/{a['dev']}")
        s.no("a stopped RAID isn't erased", "member", op="vg_create", name="bad", members=[disk(d[0])])
        for n in (d[0], d[1], d[2]):
            sh("wipefs", "--all", f"/dev/{n}")
    s.do("a RAID 5 without a file system", op="md_create", name="five", level=5, members=[disk(n) for n in d[:3]])
    five = s.state("md")
    if is_("RAID 5", five and five[0]["level"] == "raid5" and five[0]["disks"] == 3, five):
        sh("mdadm", "--stop", f"/dev/{five[0]['dev']}")
    for n in d[:3]:
        sh("wipefs", "--all", f"/dev/{n}")

    print("---- LVM")
    subprocess.run(["sfdisk", "-q", f"/dev/{d[3]}"], input="label: gpt\n,,\n", text=True, check=True)
    sh("udevadm", "settle")
    s.do("a group on a disk and a partition", op="vg_create", name="store", members=[disk(d[0]), disk(d[3], d[3] + "1")])
    g = s.state("vg")
    if is_("one group", len(g) == 1 and g[0]["name"] == "store" and len(g[0]["disks"]) == 2, g):
        g = g[0]["uuid"]
        s.do("a volume with ext4", op="lv_create", group=g, name="data", size=400 << 20, fs="ext4")
        v = s.state("lv")[0]
        is_("the volume shows", v["fs"] == "ext4" and v["plain"] and v["size"] == 400 << 20, v)
        os.makedirs("/mnt/v", exist_ok=True)
        sh("mount", v["path"], "/mnt/v")
        put("/mnt/v/x")
        s.do("larger while it is mounted", op="lv_grow", volume=v["uuid"], size=600 << 20)
        is_("the file system is larger", os.statvfs("/mnt/v").f_blocks * os.statvfs("/mnt/v").f_frsize > 500 << 20)
        sh("umount", "/mnt/v")
        s.do("larger without a mount", op="lv_grow", volume=v["uuid"], size=800 << 20)
        sh("mount", v["path"], "/mnt/v")
        s.no("too small for its files", "full", op="lv_shrink", volume=v["uuid"], size=8 << 20)
        s.do("smaller", op="lv_shrink", volume=v["uuid"], size=300 << 20)
        is_("it is unmounted", not os.path.ismount("/mnt/v"))
        is_("the size", s.state("lv")[0]["size"] == 300 << 20, s.state("lv"))
        is_("e2fsck", subprocess.run(["e2fsck", "-fn", v["path"]], capture_output=True).returncode == 0)
        sh("mount", v["path"], "/mnt/v")
        same("the file is good after the changes of the size", "/mnt/v/x")
        s.do("a snapshot", op="lv_snapshot", volume=v["uuid"], name="before", size=100 << 20)
        open("/mnt/v/x", "w").write("new")
        open("/mnt/v/y", "w").write("new")
        os.sync()
        snap = [r for r in s.state("lv") if r["snapshot"]]
        is_("the snapshot shows", snap and snap[0]["origin"] == v["uuid"] and snap[0]["used"] >= 0, snap)
        s.no("a volume with a snapshot stays", "snapshots", op="lv_remove", volume=v["uuid"])
        s.no("no smaller volume with a snapshot", "snapshots", op="lv_shrink", volume=v["uuid"], size=200 << 20)
        s.do("back to the snapshot", op="lv_merge", volume=snap[0]["uuid"])
        s.wait("the snapshot is gone", "lv", lambda r: len(r) == 1 and not r[0]["merging"])
        sh("mount", v["path"], "/mnt/v")
        same("the old file is back", "/mnt/v/x")
        is_("the new file is gone", not os.path.exists("/mnt/v/y"))
        s.do("another disk", op="vg_add", group=g, members=[disk(d[1])])
        s.no("a group with a volume stays", "volumes", op="vg_remove", group=g)
        for fs in ("xfs", "btrfs"):
            s.do(f"a volume with {fs}", op="lv_create", group=g, name=f"v{fs}", size=400 << 20, fs=fs)
            w = [r for r in s.state("lv") if r["name"] == f"v{fs}"][0]
            os.makedirs(f"/mnt/{fs}", exist_ok=True)
            s.no(f"{fs} grows only when it is open", "closed", op="lv_grow", volume=w["uuid"], size=500 << 20)
            sh("mount", w["path"], f"/mnt/{fs}")
            s.do(f"larger with {fs}", op="lv_grow", volume=w["uuid"], size=500 << 20)
            is_(f"{fs} is larger", os.statvfs(f"/mnt/{fs}").f_blocks * os.statvfs(f"/mnt/{fs}").f_frsize > 420 << 20)
            s.no(f"{fs} doesn't get smaller", "content", op="lv_shrink", volume=w["uuid"], size=300 << 20)
            s.do(f"remove the volume with {fs}", op="lv_remove", volume=w["uuid"])
        s.do("remove the volume", op="lv_remove", volume=v["uuid"])
        s.do("remove the group", op="vg_remove", group=g)
        is_("nothing of LVM is there", not s.state("vg") and not s.state("lv"))
        is_("the disks are blank for other uses", subprocess.run(["blkid", "-p", f"/dev/{d[0]}"], capture_output=True).returncode == 2)

    print("---- Btrfs")
    sh("mkfs.btrfs", "-q", "-f", "-L", "Photos", f"/dev/{d[0]}")
    sh("udevadm", "trigger", "--settle", f"/dev/{d[0]}")
    os.makedirs("/mnt/p", exist_ok=True)
    sh("mount", f"/dev/{d[0]}", "/mnt/p")
    f = s.state("btrfs")
    if is_("one file system", len(f) == 1 and f[0]["label"] == "Photos" and f[0]["points"] == ["/mnt/p"], f):
        f = f[0]["uuid"]
        s.do("a subvolume", op="sub_create", fs=f, sub=5, name="docs")
        is_("it is there", os.path.isdir("/mnt/p/docs"))
        put("/mnt/p/docs/x")
        u = s.state("sub")[0]
        s.do("a snapshot", op="sub_snapshot", fs=f, sub=u["sub"], name="before", read_only=True)
        same("the file is in the snapshot", "/mnt/p/docs/.snapshots/before/x")
        subs = s.state("sub")
        n = [r for r in subs if r["snapshot"]]
        is_("the snapshot shows", n and n[0]["read_only"] and n[0]["path"] == "docs/.snapshots/before", subs)
        s.no("a subvolume with another one inside stays", "children", op="sub_delete", fs=f, sub=u["sub"], uuid=u["uuid"])
        e = s.plan(op="sub_snapshot", fs=f, sub=u["sub"], name="before", read_only=True)
        e = s.ask("pool_apply", {"pool": e["pool"]})[1]
        is_("a name is there once", e.get("code") == "name" and e.get("check") == "first", e)
        s.do("delete the snapshot", op="sub_delete", fs=f, sub=n[0]["sub"], uuid=n[0]["uuid"])
        s.do("delete the subvolume", op="sub_delete", fs=f, sub=u["sub"], uuid=u["uuid"])
        is_("both are gone", not os.path.exists("/mnt/p/docs"))
        is_("no private mount stays", "conqueror-btrfs" not in open("/proc/mounts").read() and not [x for x in os.listdir("/run") if x.startswith("conqueror-btrfs")])
        put("/mnt/p/x")
        s.do("a check", op="scrub_start", fs=f)
        s.wait("the check ends", "btrfs", lambda r: r[0]["scrub"]["state"] == "done" and not r[0]["scrub"]["errors"])
        s.do("a balance", op="balance_start", fs=f, usage=100)
        s.wait("the balance ends", "btrfs", lambda r: r[0]["balance"]["state"] == "")
        same("the file is good", "/mnt/p/x")
        s.p.stdin.close()
    is_("the session ends", s.p.wait(20) == 0)
    print(f"---- {GOOD} good, {BAD} bad")
    return BAD != 0


sys.exit(main())

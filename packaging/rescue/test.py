"""Starts the rescue image in qemu (in the container of Containerfile.test) and checks it. See test.sh.

For each mode: make test disks, start from the image as a USB stick, wait for the report of the system, take a picture of the
screen, press the power button, and compare each disk byte for byte with the state before the start."""
import hashlib, json, os, shutil, socket, subprocess, sys, time

OUT = "/out"
TIMEOUT = int(os.environ.get("CQR_TIMEOUT", "1500"))


def sh(*args, **kw):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL, **kw)


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while block := f.read(1 << 22):
            h.update(block)
    return h.hexdigest()


def disk(path, mib, label, parts):
    """A disk file with a partition table. parts: (MiB, type, file system) from 1 MiB on."""
    with open(path, "wb") as f:
        f.truncate(mib << 20)
    start, script = 1, f"label: {label}\n"
    for size, kind, _ in parts:
        script += f"start={start * 2048}, size={size * 2048}, type={kind}\n"
        start += size
    sh("sfdisk", "-q", path, input=script.encode())
    start = 1
    for size, _, fs in parts:
        one = path + ".part"
        with open(one, "wb") as f:
            f.truncate(size << 20)
        if fs == "ntfs":
            sh("mkntfs", "-F", "-q", "-f", "-L", "Windows", one)
        elif fs == "ext4":
            sh("mkfs.ext4", "-q", "-F", "-L", "data", one)
        elif fs == "swap":
            sh("mkswap", one)
        elif fs == "vfat":
            sh("mkfs.fat", "-F", "32", "-n", "EFI", one)
        with open(one, "rb") as src, open(path, "r+b") as dst:
            dst.seek(start << 20)
            shutil.copyfileobj(src, dst, 1 << 22)
        os.remove(one)
        start += size


class Qmp:
    def __init__(self, path):
        end = time.time() + 30
        while True:
            try:
                self.s = socket.socket(socket.AF_UNIX)
                self.s.connect(path)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.2)
        self.f = self.s.makefile("rw")
        self.f.readline()
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.f.flush()
        while True:
            line = self.f.readline()
            if not line:
                return None
            r = json.loads(line)
            if "return" in r or "error" in r:
                return r


def firmware(mode, run):
    if mode == "bios":
        return ["-machine", "q35"]
    secure = mode == "secureboot"
    code = "/usr/share/OVMF/OVMF_CODE_4M.secboot.fd" if secure else "/usr/share/OVMF/OVMF_CODE_4M.fd"
    shutil.copy("/usr/share/OVMF/OVMF_VARS_4M.ms.fd" if secure else "/usr/share/OVMF/OVMF_VARS_4M.fd", run + "/vars.fd")
    a = ["-machine", "q35,smm=on" if secure else "q35",
         "-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={code}",
         "-drive", f"if=pflash,format=raw,unit=1,file={run}/vars.fd"]
    if secure:
        a += ["-global", "driver=cfi.pflash01,property=secure,value=on"]
    return a


def one(mode):
    run = f"{OUT}/{mode}"
    shutil.rmtree(run, ignore_errors=True)
    os.makedirs(run)
    stick, sata, nvme = run + "/stick.img", run + "/sata.img", run + "/nvme.img"
    shutil.copy("/image.img", stick)
    with open(stick, "r+b") as f:       # a real stick is larger than the image
        f.truncate(os.path.getsize(stick) + (64 << 20))
    disk(sata, 200, "gpt", [(64, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B", "vfat"), (64, "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", "ntfs"),
                            (32, "0657FD6D-A4AB-43C4-84E5-0933C84B4F4F", "swap"), (32, "0FC63DAF-8483-4772-8E79-3D69D8477DE4", "ext4")])
    disk(nvme, 100, "dos", [(98, "7", "ntfs")])
    before = {p: sha(p) for p in (stick, sata, nvme)}

    kvm = os.access("/dev/kvm", os.W_OK)
    args = ["qemu-system-x86_64", "-display", "none", "-vga", "none", "-device", "virtio-vga,xres=1280,yres=800",
            "-accel", "kvm" if kvm else "tcg,thread=multi,tb-size=512", "-cpu", "host" if kvm else "max", "-smp", "4",
            "-m", os.environ.get("CQR_MEM", "4096"), "-nic", "none",
            "-device", "qemu-xhci", "-device", "usb-kbd", "-device", "usb-tablet",
            "-drive", f"if=none,id=stick,format=raw,file={stick}", "-device", "usb-storage,drive=stick,bootindex=0,removable=on",
            "-drive", f"if=none,id=sata,format=raw,file={sata}", "-device", "ide-hd,drive=sata",
            "-drive", f"if=none,id=nvme,format=raw,file={nvme}", "-device", "nvme,drive=nvme,serial=CQTEST",
            "-device", "virtio-serial", "-chardev", f"file,id=report,path={run}/report.txt",
            "-device", "virtserialport,chardev=report,name=org.conqueror.rescue",
            "-serial", f"file:{run}/serial.log", "-qmp", "unix:/tmp/qmp.sock,server=on,wait=off",
            "-qmp", "unix:/tmp/qmp-hand.sock,server=on,wait=off"]      # a second one for a person who looks at a failed start + firmware(mode, run)
    start = time.time()
    with open(run + "/qemu.log", "w") as log:
        q = subprocess.Popen(args, stdout=log, stderr=log)
    bad = []
    try:
        qmp = Qmp("/tmp/qmp.sock")
        shot = time.time()
        report = []
        while time.time() - start < TIMEOUT and q.poll() is None:
            if os.path.exists(run + "/report.txt"):
                report = open(run + "/report.txt", errors="replace").read().splitlines()
                if report and report[-1] == "done":
                    break
            if time.time() - shot > 60:      # the last picture tells why a start stopped
                qmp.cmd("screendump", filename=run + "/progress.png", format="png")
                shot = time.time()
            time.sleep(5)
        seconds = int(time.time() - start)
        time.sleep(5 if kvm else 30)
        qmp.cmd("screendump", filename=run + "/screen.png", format="png")
        values = dict(l.split("=", 1) for l in report if "=" in l and not l.startswith(("log ", "lsblk ")))
        if not report or report[-1] != "done":
            bad.append("no report from the system")
        else:
            want = {"disks_view": "opened", "swaps": "0", "disk_mounts": "0", "conqueror": "1", "ssh": "0", "polkit": "yes",
                    "pkexec": "0", "hostname": "conqueror-rescue", "firmware": "bios" if mode == "bios" else "uefi",
                    "secureboot": "1" if mode == "secureboot" else "0"}
            bad += [f"{k} is {values.get(k)!r}, not {v!r}" for k, v in want.items() if values.get(k) != v]
        qmp.cmd("system_powerdown")
        try:
            q.wait(timeout=400)
        except subprocess.TimeoutExpired:
            bad.append("the power button did not power off")
    finally:
        if q.poll() is None:
            q.kill()
            q.wait()
    for p, h in before.items():
        if sha(p) != h:
            bad.append(f"{os.path.basename(p)} changed")
    for p in before:
        os.remove(p)
    print(f"== {mode}: {'PASS' if not bad else 'FAIL'} (report after {seconds} s, {'KVM' if kvm else 'TCG'})")
    for b in bad:
        print("   " + b)
    print("\n".join("   " + l for l in report))
    sys.stdout.flush()
    return not bad


if __name__ == "__main__":
    results = [one(m) for m in (sys.argv[1:] or ["secureboot", "uefi", "bios"])]
    sys.exit(0 if all(results) else 1)

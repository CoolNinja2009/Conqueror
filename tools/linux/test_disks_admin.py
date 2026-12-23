#!/usr/bin/env python3
"""test_disks_admin.py <ConquerorAdmin> <loop device> <folder>: jobs with one wrong value for "ConquerorAdmin disks", as root.

test_disks.sh starts it with a loop device whose file is in <folder>. Each job is a restore or a clone to this device, which would write.
Each one must end with the expected error code. test_disks.sh compares the bytes of the file before and after."""
import array, copy, json, os, socket, subprocess, sys

helper, dev, folder = sys.argv[1:4]
name = os.path.basename(dev)
sysdir = '/sys/block/' + name


def read(path):
    with open(path) as f:
        return f.read().strip()


if not name.startswith('loop') or not read(sysdir + '/loop/backing_file').startswith(os.path.realpath(folder) + '/'):
    sys.exit('STOP: ' + dev + ' is not a loop device of this test')


def value(line, key):
    return dict(w.split('=', 1) for w in line.split() if '=' in w).get(key, '')


env = dict(os.environ)
lines = subprocess.run([os.path.dirname(helper) + '/test_linux_disks', 'tool', 'list'], capture_output=True, text=True).stdout.splitlines()
disk_line = next(l for l in lines if l.startswith('disk ' + dev + ' '))
part_line = next(l for l in lines if l.startswith('part ' + dev + ' 1 '))
part = {'number': 1, 'start': int(value(part_line, 'start')), 'length': int(value(part_line, 'length')), 'guid': value(part_line, 'guid'), 'fs': 'ext4', 'swap': False}
disk = {'path': dev, 'serial': value(disk_line, 'serial'), 'guid': value(disk_line, 'guid'), 'style': 'gpt', 'size': int(value(disk_line, 'size')),
        'seq': int(read(sysdir + '/diskseq')), 'parts': [part]}
good = {'v': 1, 'op': 'restore', 'part': 1, 'disk': disk}

# a correct image for the restore, of another file system
image, source = folder + '/admin.pcl', folder + '/admin.ext4'
with open(source, 'wb') as f:
    f.truncate(64 << 20)
subprocess.run(['mkfs.ext4', '-q', '-F', source], check=True)
subprocess.run(['partclone.ext4', '-c', '-s', source, '-o', image, '-L', '/dev/null'], check=True, capture_output=True)


def run(job, with_file=True, raw=None):
    """The last event of the helper."""
    path = folder + '/admin.sock'
    if os.path.exists(path):
        os.unlink(path)
    s = socket.socket(socket.AF_UNIX)
    s.bind(path)
    s.listen(1)
    s.settimeout(60)
    clean = {k: v for k, v in env.items() if k != 'PKEXEC_UID'}
    p = subprocess.Popen([helper, 'disks', path], env=clean)
    c, _ = s.accept()
    c.settimeout(120)
    line = raw if raw is not None else (json.dumps(job) + '\n').encode()
    fd = os.open(image, os.O_RDONLY)
    extra = [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array('i', [fd]))] if with_file else []
    c.sendmsg([line], extra)
    if raw is not None:
        c.shutdown(socket.SHUT_WR)
    data = b''
    while True:
        try:
            b = c.recv(65536)
        except ConnectionResetError:
            break
        if not b:
            break
        data += b
    p.wait(60)
    os.close(fd)
    c.close()
    s.close()
    events = [json.loads(l) for l in data.splitlines() if l]
    return events[-1] if events else {}


failed = 0


def expect(text, code, job, **more):
    global failed
    got = run(job, **more)
    right = got.get('event') == 'error' and got.get('code') == code
    failed += not right
    print('%-6s%s: %s' % ('ok' if right else 'FAIL', text, code if right else got))


def changed(**values):
    j = copy.deepcopy(good)
    j['disk'].update(values)
    return j


def changed_part(**values):
    j = copy.deepcopy(good)
    j['disk']['parts'][0].update(values)
    return j


expect('another serial number', 'identity', changed(serial='X'))
expect('no serial number', 'identity', changed(serial=''))
expect('another size', 'identity', changed(size=disk['size'] + 512))
expect('another diskseq', 'identity', changed(seq=disk['seq'] + 1))
expect('another disk GUID', 'identity', changed(guid='00000000-0000-0000-0000-000000000001'))
expect('another start', 'identity', changed_part(start=part['start'] + 512, length=part['length'] - 512))
expect('another length', 'identity', changed_part(length=part['length'] - 512))
expect('another partition GUID', 'identity', changed_part(guid='00000000-0000-0000-0000-000000000001'))
two = copy.deepcopy(good)
two['disk']['parts'].append(dict(part, number=2, start=disk['size'] - (2 << 20), length=1 << 20))
expect('a partition that is not there', 'identity', two)
none = copy.deepcopy(good)
none['disk']['parts'] = []
none['part'] = 0
expect('no partitions in the job', 'identity', none)
expect('a partition as the disk', 'identity', changed(path=dev + 'p1'))
expect('a device that is no disk', 'identity', changed(path='/dev/null'))
expect('a path outside /dev', 'protocol', changed(path='/etc/passwd'))
expect('a partition that the job does not name', 'protocol', dict(good, part=3))
expect('an unknown operation', 'protocol', dict(good, op='wipe'))
expect('no image', 'protocol', good, with_file=False)
expect('the same disk two times', 'protocol', dict(good, op='clone', part=0, target=disk))
expect('a line without an end', 'protocol', None, raw=b'{"v":1,"op":"restore"')
expect('not JSON', 'protocol', None, raw=b'hello\n')

# The partition is mounted, first by the user and then as a part of the running system (only in the guest)
target = folder + '/admin.mnt'
os.makedirs(target, exist_ok=True)
subprocess.run(['mount', '-o', 'ro,noload', dev + 'p1', target], check=True)
expect('a partition that is mounted', 'busy', good)
subprocess.run(['umount', target], check=True)
if os.environ.get('DISKS_GUEST') == '1':
    subprocess.run(['mount', '-o', 'ro,noload', dev + 'p1', '/home'], check=True)
    expect('a partition with /home', 'locked', good)
    subprocess.run(['umount', '/home'], check=True)
sys.exit(failed != 0)

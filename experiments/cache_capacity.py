#!/usr/bin/env python3
"""Disposable dm-cache experiment. No host sudo, mounts, or physical-device writes."""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import sys

COMMANDS = ['qemu-system-x86_64', 'gcc', 'cpio', 'zstd', 'modprobe', 'dmsetup', 'mount', 'kmod', 'ldd', 'timeout']
for cmd in COMMANDS:
    if not shutil.which(cmd):
        sys.exit(f'Missing host tool: {cmd}')
if os.geteuid() == 0:
    sys.exit('Run as your normal user, not root.')
# Functional guest runners may explicitly select TCG; benchmarks retain KVM.
vm_accel = globals().get('vm_accel', 'kvm')
if vm_accel == 'kvm' and not os.access('/dev/kvm', os.R_OK | os.W_OK):
    sys.exit('KVM is not accessible to this user.')
if shutil.disk_usage(pathlib.Path.home()).free < 1024**3:
    sys.exit('At least 1 GiB of free space is required.')
kernel = pathlib.Path('/usr/lib/modules') / os.uname().release / 'vmlinuz'
busybox = pathlib.Path('/usr/lib/initcpio/busybox')
if not kernel.is_file() or not busybox.is_file():
    sys.exit('Matching Arch kernel image or initcpio BusyBox is missing.')
base = pathlib.Path(tempfile.mkdtemp(prefix='stratum-lab-', dir=pathlib.Path.home()))
print(f'LAB_DIR={base}', flush=True)
root = base / 'root'
for name in ['bin', 'sbin', 'usr/bin', 'dev', 'proc', 'sys', 'run', 'tmp', 'modules', 'etc']:
    (root / name).mkdir(parents=True, exist_ok=True)

def copy(src, dest):
    p = root / dest.lstrip('/')
    p.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, p)

def binary(src, dest):
    copy(src, dest)
    out = subprocess.check_output(['ldd', str(src)], text=True)
    if 'not found' in out:
        raise RuntimeError(f'Missing shared library: {src}\n{out}')
    for line in out.splitlines():
        for path in re.findall(r'(/[^\s()]+)', line):
            if os.path.isfile(path):
                copy(path, path)

binary(busybox, '/bin/busybox')
for app in ['sh', 'cat', 'mkdir', 'sleep', 'sync', 'poweroff', 'ls', 'dd', 'sha256sum', 'mknod', 'echo']:
    (root / 'bin' / app).symlink_to('busybox')
for cmd in ['dmsetup', 'mount', 'kmod']:
    binary(shutil.which(cmd), '/usr/bin/' + cmd)
(root / 'usr/bin/insmod').symlink_to('kmod')
# Arch binaries use the system dynamic linker and library locations.
for name in ['lib', 'lib64']:
    p = root / name
    if not p.exists():
        p.symlink_to('usr/lib')

modules = []
for module in ['dm_cache', 'dm_cache_smq', 'dm_delay']:
    out = subprocess.check_output(['modprobe', '--show-depends', module], text=True)
    for line in out.splitlines():
        if line.startswith('insmod '):
            p = line.split()[1]
            if p not in modules:
                modules.append(p)
for i, p in enumerate(modules):
    dest = root / 'modules' / f'{i}.ko'
    if p.endswith('.zst'):
        with dest.open('wb') as f:
            subprocess.run(['zstd', '-dc', p], stdout=f, check=True)
    elif p.endswith('.ko'):
        shutil.copy2(p, dest)
    else:
        sys.exit(f'Unsupported module compression: {p}')

code = r'''
#define _GNU_SOURCE
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mount.h>
static double now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "guest-bootstrap")) {
        printf("GUEST_UID=%u EUID=%u\\n", (unsigned)getuid(), (unsigned)geteuid());
        if (mount("proc", "/proc", "proc", 0, NULL)) { perror("guest proc"); return 1; }
        if (mount("sysfs", "/sys", "sysfs", 0, NULL)) { perror("guest sysfs"); return 1; }
        if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL)) { perror("guest devtmpfs"); return 1; }
        return 0;
    }
    if (argc != 3) return 2;
    int mode = !strcmp(argv[1],"read") ? 0 : !strcmp(argv[1],"seed") ? 1 :
               !strcmp(argv[1],"change") ? 2 : !strcmp(argv[1],"verify") ? 3 : 4;
    if (mode == 4) return 2;
    int fd = open(argv[2], (mode == 1 || mode == 2 ? O_RDWR : O_RDONLY) | O_DIRECT);
    if (fd < 0) { perror("open"); return 1; }
    unsigned char *buf;
    if (posix_memalign((void **)&buf, 4096, 4096)) return 1;
    int n = mode == 0 ? 256 : mode == 1 ? 32 : 1;
    double t = now();
    for (int i = 0; i < n; i++) {
        unsigned block = mode == 0 ? (i * 17u) % 32u : mode == 1 ? (unsigned)i : 0;
        off_t off = (off_t)block * 65536;
        unsigned char pattern = mode >= 2 ? 0xa5 : (unsigned char)(block + 1);
        if (mode == 1 || mode == 2) {
            memset(buf, pattern, 4096);
            if (pwrite(fd, buf, 4096, off) != 4096) { perror("write"); return 1; }
        } else {
            if (pread(fd, buf, 4096, off) != 4096) { perror("read"); return 1; }
            for (int j = 0; j < 4096; j++) {
                if (buf[j] != pattern) {
                    fprintf(stderr, "Mismatch block %u byte %d\n", block, j); return 1;
                }
            }
        }
    }
    if ((mode == 1 || mode == 2) && fsync(fd)) { perror("fsync"); return 1; }
    printf("RESULT %s %s operations=%d seconds=%.6f verified=yes\n", argv[1], argv[2], n, now()-t);
    close(fd); free(buf); return 0;
}
'''
code = pathlib.Path(__file__).with_name('cache_capacity.c').read_text()
(base / 'bench.c').write_text(code)
subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread', str(base / 'bench.c'), '-o', str(base / 'bench')], check=True)
binary(base / 'bench', '/usr/bin/bench')

init = '''#!/bin/sh
export PATH=/bin:/usr/bin:/sbin
export DM_DISABLE_UDEV=1
set -e
trap 'echo LAB_FAILURE; poweroff -f' EXIT
bench guest-bootstrap
mkdir -p /dev/mapper
echo LAB_BOOT
'''
for i in range(len(modules)):
    init += f'insmod /modules/{i}.ko\n'
init += '''
dmsetup version
dmsetup targets
# Only disposable guest virtio disks, with explicit size checks.
for d in vda vdb vdc vdd vde vdf vdg; do test -b /dev/$d; done
test "$(cat /sys/block/vda/size)" = 2097152
test "$(cat /sys/block/vdb/size)" = 131072
test "$(cat /sys/block/vdd/size)" = 262144
test "$(cat /sys/block/vdf/size)" = 524288
for d in vdc vde vdg; do test "$(cat /sys/block/$d/size)" = 32768; done
bench seed /dev/vda
dmsetup --noudevsync --noudevrules create slow --table "0 2097152 delay /dev/vda 0 10 /dev/vda 0 0"
dmsetup mknodes
run_trace() {
    for phase in mixed1 mixed2 scan mixed3; do
        echo PHASE "$phase"
        case "$phase" in scan) bench scan "$1";; *) bench mixed "$1";; esac
        if test "$1" = /dev/mapper/hybrid; then dmsetup status hybrid; fi
    done
}
echo CONFIG baseline
run_trace /dev/mapper/slow
for spec in 64:vdb:vdc 128:vdd:vde 256:vdf:vdg; do
    size=${spec%%:*}
    rest=${spec#*:}
    cache=${rest%%:*}
    meta=${rest#*:}
    echo CONFIG "$size"
    dmsetup --noudevsync --noudevrules create hybrid --table "0 2097152 cache /dev/$meta /dev/$cache /dev/mapper/slow 512 1 writethrough smq 0"
    dmsetup mknodes
    dmsetup status hybrid
    run_trace /dev/mapper/hybrid
    dmsetup --noudevsync --noudevrules remove hybrid
done
dmsetup --noudevsync --noudevrules remove slow
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''
(root / 'init').write_text(init)
(root / 'init').chmod(0o755)
# Exclusive creation in a fresh private directory, not existing devices or files.
images = [('origin.raw', 1024 << 20)] + [(name, size << 20) for n in (64, 128, 256) for name, size in [(f'cache-{n}.raw', n), (f'meta-{n}.raw', 16)]]
for name, size in images:
    with (base / name).open('xb') as f:
        f.truncate(size)
with (base / 'initramfs.cpio').open('wb') as f:
    subprocess.run(['bash', '-o', 'pipefail', '-c', 'find . -print0 | cpio --null -o -H newc --quiet'], cwd=root, stdout=f, check=True)
cmd = ['timeout', '--foreground', '120', 'qemu-system-x86_64', '-nodefaults', '-no-reboot', '-machine', 'q35,accel=kvm', '-cpu', 'host', '-m', '512', '-smp', '2', '-display', 'none', '-serial', 'stdio', '-monitor', 'none', '-nic', 'none', '-kernel', str(kernel), '-initrd', str(base / 'initramfs.cpio'), '-append', 'console=ttyS0 rdinit=/init quiet loglevel=4 panic=-1']
for idx, (name, _) in enumerate(images):
    cmd += ['-drive', f'if=virtio,index={idx},format=raw,file={base/name},cache=none']
print('START_VM', flush=True)
success = False
with (base / 'vm.log').open('w') as f:
    p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
    try:
        for line in p.stdout:
            print(line, end='', flush=True)
            f.write(line); f.flush()
            if line.strip() == 'LAB_SUCCESS':
                success = True
    except KeyboardInterrupt:
        p.terminate()
        raise
    finally:
        rc = p.wait()
print(f'VM_EXIT={rc} LAB_DIR={base}', flush=True)
if not success or rc:
    sys.exit('Test did not complete successfully; inspect vm.log. No host disk mappings were created.')
print('Guest checks passed. This is a synthetic raw-block experiment, not a real HDD or game benchmark.')

#!/usr/bin/env python3
"""File-backed hybrid filesystem inside a disposable KVM guest only."""
import pathlib
src=pathlib.Path(__file__).with_name('cache_capacity.py')
exec(compile(src.read_text().split("code = r'''",1)[0],str(src),'exec'))
for cmd in ['mkfs.ext4','mkfs.btrfs','fallocate','chattr','losetup','e2fsck']:
 binary(shutil.which(cmd),'/usr/bin/'+cmd)
subprocess.run(['gcc','-O2','-Wall','-Wextra','-Werror',str(pathlib.Path(__file__).with_name('filesystem_helpers.c')),'-o',str(base/'fsctl')],check=True)
binary(base/'fsctl','/usr/bin/fsctl')
loop_module=subprocess.check_output(['modinfo','-F','filename','loop'],text=True).strip()
with (root/'modules'/'loop.ko').open('wb') as f:
 subprocess.run(['zstd','-dc',loop_module],stdout=f,check=True)
init='''#!/bin/sh
export PATH=/bin:/usr/bin:/sbin
export DM_DISABLE_UDEV=1
set -e
trap 'echo LAB_FAILURE; poweroff -f' EXIT
fsctl bootstrap
mkdir -p /dev/mapper /bulk /fast /game
'''
for i in range(len(modules)): init+=f'insmod /modules/{i}.ko\n'
init+=r'''
insmod /modules/loop.ko
test "$(cat /sys/block/vda/size)" = 524288
test "$(cat /sys/block/vdb/size)" = 524288
mkfs.ext4 -q -F /dev/vda
mkfs.btrfs -q -f /dev/vdb
fsctl attach ext4 /dev/vda /bulk
fsctl attach btrfs /dev/vdb /fast
mkdir /fast/cache
chattr +C /fast/cache
fallocate -l 128M /bulk/origin.img
fallocate -l 16M /fast/cache/data.img
fallocate -l 16M /fast/cache/meta.img
origin=$(losetup --find --show --direct-io=on /bulk/origin.img)
cache=$(losetup --find --show --direct-io=on /fast/cache/data.img)
meta=$(losetup --find --show --direct-io=on /fast/cache/meta.img)
losetup -l -O NAME,BACK-FILE,DIO
for loop in "$origin" "$cache" "$meta"; do
 test "$(cat /sys/block/\${loop##*/}/loop/dio)" = 1
done
dmsetup --noudevsync --noudevrules create hybrid --table "0 262144 cache $meta $cache $origin 128 1 writethrough smq 0"
dmsetup mknodes
mkfs.ext4 -q -F /dev/mapper/hybrid
fsctl attach ext4 /dev/mapper/hybrid /game
dd if=/dev/urandom of=/game/assets bs=1M count=24
sync
echo FIRST_HASH
sha256sum /game/assets
dd if=/dev/urandom of=/game/assets bs=1M count=1 seek=4 conv=notrunc
sync
expected=$(sha256sum /game/assets)
echo EXPECTED "$expected"
fsctl detach /game
dmsetup status hybrid
dmsetup --noudevsync --noudevrules remove hybrid
e2fsck -fn "$origin"
fsctl attachro ext4 "$origin" /game
actual=$(sha256sum /game/assets)
echo RECOVERED "$actual"
test "$actual" = "$expected"
fsctl detach /game
losetup -d "$meta" "$cache" "$origin"
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''
(root/'init').write_text(init.replace(chr(92)+'$','$'))
(root/'init').chmod(0o755)
for name in ['bulk.raw','fast.raw']:
 with (base/name).open('xb') as f:f.truncate(256<<20)
with (base/'initramfs.cpio').open('wb') as f:
 subprocess.run(['bash','-o','pipefail','-c','find . -print0 | cpio --null -o -H newc --owner=0:0 --quiet'],cwd=root,stdout=f,check=True)
cmd=['timeout','--foreground','180' if vm_accel == 'tcg' else '90','qemu-system-x86_64','-nodefaults','-no-reboot','-machine',f'q35,accel={vm_accel}','-cpu','max' if vm_accel == 'tcg' else 'host','-m','768','-smp','2','-display','none','-serial','stdio','-monitor','none','-nic','none','-kernel',str(kernel),'-initrd',str(base/'initramfs.cpio'),'-append','console=ttyS0 rdinit=/init quiet loglevel=4 panic=-1']
for i,name in enumerate(['bulk.raw','fast.raw']):
 cmd+=['-drive',f'if=virtio,index={i},format=raw,file={base/name},cache=none']
with (base/'filesystem.log').open('w') as f:
 p=subprocess.Popen(cmd,stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,bufsize=1)
 ok=False
 for line in p.stdout:
  print(line,end='',flush=True);f.write(line);f.flush()
  if line.strip()=='LAB_SUCCESS':ok=True
 rc=p.wait()
print('FS_EXIT',rc,base,flush=True)
if not ok or rc:sys.exit(1)

#!/usr/bin/env python3
"""Run the opt-in native binary in a disposable VM without its guest boot flag."""
import pathlib

provision_script = pathlib.Path(__file__).with_name('cli_provisioning.py')
prefix = provision_script.read_text().split('mkdir /fast/stratum-cache', 1)[0]
exec(compile(prefix + "'''\n", str(provision_script), 'exec'))
native = fs_script.parent.parent / 'build' / 'native' / 'stratum'
if not native.is_file():
    sys.exit('Build the explicit native pilot binary first')
binary(native, '/usr/bin/stratum-native')
binary(shutil.which('setpriv'), '/usr/bin/setpriv')
init += r'''
dir=/bulk/stratum-origin
target=$dir/data
if stratum create /bulk /fast 128M 16M; then exit 1; fi
test ! -e "$dir"
if stratum-native create /bulk /fast 128M 16M --prepare-only; then exit 1; fi
if stratum-native create /bulk /fast 128M 16M --owner 0:1000; then exit 1; fi
if stratum-native create /bulk /fast 128M 16M --owner 1000:4294967295; then exit 1; fi
test ! -e "$dir"
if setpriv --reuid=1000 --regid=1000 --clear-groups stratum-native create /bulk /fast 128M 16M; then exit 1; fi
test ! -e "$dir"
echo NATIVE_GATE_OK

stratum-native create /bulk /fast 128M 16M --owner 1000:1000
test "$(stat -c %u:%g:%a "$target")" = 1000:1000:700
test "$(stat -c %u:%g:%a "$dir")" = 0:0:711
test "$(stat -c %u:%g:%a "$dir/origin.img")" = 0:0:600
setpriv --reuid=1000 --regid=1000 --clear-groups /bin/sh -c 'echo application-data > /bulk/stratum-origin/data/payload'
if setpriv --reuid=1000 --regid=1000 --clear-groups cat "$dir/origin.img"; then exit 1; fi
if setpriv --reuid=1000 --regid=1000 --clear-groups cat "$dir/volume.conf"; then exit 1; fi
if setpriv --reuid=1001 --regid=1001 --clear-groups cat "$target/payload"; then exit 1; fi
if setpriv --reuid=1000 --regid=1000 --clear-groups stratum-native close "$dir"; then exit 1; fi
echo USER_ACCESS_OK
stratum-native close "$dir"
if setpriv --reuid=1000 --regid=1000 --clear-groups /bin/sh -c 'echo x > /bulk/stratum-origin/data/hidden'; then exit 1; fi
echo CLOSED_ACCESS_OK
stratum-native open "$dir"
test "$(setpriv --reuid=1000 --regid=1000 --clear-groups cat "$target/payload")" = application-data
test "$(stat -c %u:%g:%a "$target")" = 1000:1000:700
stratum-native close "$dir"
for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
echo NATIVE_REOPEN_OK
before=$(sha256sum "$dir/volume.conf" "$dir/origin.img" /fast/stratum-cache/cache.img /fast/stratum-cache/metadata.img)
if stratum-native resize "$dir" 256M 32M; then exit 1; fi
if stratum-native resume-resize "$dir"; then exit 1; fi
if setpriv --reuid=1000 --regid=1000 --clear-groups stratum-native resize-plan "$dir" 256M 32M; then exit 1; fi
stratum-native resize-plan "$dir" 256M 32M
test ! -e "$dir/resize.intent"
test "$before" = "$(sha256sum "$dir/volume.conf" "$dir/origin.img" /fast/stratum-cache/cache.img /fast/stratum-cache/metadata.img)"
echo NATIVE_RESIZE_PLAN_UNCHANGED
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''
suffix = fs_script.read_text().split("(root/'init').write_text", 1)[1]
suffix = "(root/'init').write_text" + suffix
suffix = suffix.replace("256<<20", "2048<<20")
suffix = suffix.replace("filesystem.log", "native-permissions.log")
exec(compile(suffix, str(fs_script), 'exec'))

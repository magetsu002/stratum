#!/usr/bin/env python3
"""Inject guest power loss inside resize2fs and between fsync and rename."""
import pathlib

source = pathlib.Path(__file__).with_name('cli_resize_finish.py')
exec(compile(source.read_text().split("first = vm('resize-published-crash'", 1)[0], str(source), 'exec'))
shim = base / 'resize_fault.so'
subprocess.run(['gcc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                str(source.parent.parent / 'tests' / 'resize_fault_preload.c'), '-ldl', '-o', str(shim)], check=True)
(root / 'resize_fault.so').write_bytes(shim.read_bytes())

create = setup + r'''
dir=/bulk/stratum-origin
stratum create /bulk /fast 128M 16M
dd if=/dev/urandom of="$dir/data/payload" bs=1M count=8
sync
echo EXPECTED "$(sha256sum "$dir/data/payload")"
test "$(stratum close "$dir")" = Closed
''' + common + r'''
resize-journal-test begin "$id"
'''
staged = vm('resize-staged-crash', create + r'''
STRATUM_GUEST_RESIZE_FAULT=manifest-staged resize-journal-test finish "$id"
exit 1
''', disks, True)
assert 'MANIFEST_STAGED\n' in staged
expected = re.search(r'^EXPECTED ([0-9a-f]{64}) ', staged, re.M).group(1)
vm('resize-staged-resume', both + common + r'''
test -f "$dir/volume.conf.resize-new"
grep -qx origin_bytes=134217728 "$dir/volume.conf"
blocked
resize-journal-test finish "$id"
test ! -e "$dir/resize.intent"
test ! -e "$dir/volume.conf.resize-new"
stratum open "$dir"
actual=$(sha256sum "$dir/data/payload" | cut -d ' ' -f 1)
echo STAGED_RECOVERED "$actual"
test "$actual" = EXPECTED_HASH
test "$(stratum close "$dir")" = Closed
fsctl detach /fast
fsctl detach /bulk
echo STAGED_RESUME_OK
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''.replace('EXPECTED_HASH', expected), disks)
# Fresh images for the more dangerous in-tool interruption.
disks = ['tool-bulk.raw', 'tool-fast.raw']
for name in disks:
    with (base / name).open('xb') as f:
        f.truncate(2048 << 20)
tool = vm('resize-tool-crash', create + r'''
mv /usr/bin/resize2fs /usr/bin/resize2fs.real
cat >/usr/bin/resize2fs <<'EOF'
#!/bin/sh
LD_PRELOAD=/resize_fault.so exec /usr/bin/resize2fs.real "$@"
EOF
chmod 755 /usr/bin/resize2fs
resize-journal-test finish "$id"
exit 1
''', disks, True)
assert 'RESIZE_TOOL_WRITE_COMPLETED\n' in tool
expected = re.search(r'^EXPECTED ([0-9a-f]{64}) ', tool, re.M).group(1)
vm('resize-tool-resume', both + common + r'''
blocked
if resize-journal-test finish "$id"; then
    test ! -e "$dir/resize.intent"
    stratum open "$dir"
    actual=$(sha256sum "$dir/data/payload" | cut -d ' ' -f 1)
    echo TOOL_RECOVERED "$actual"
    test "$actual" = EXPECTED_HASH
    test "$(stratum close "$dir")" = Closed
    echo TOOL_RESUME_OK
else
    # A damaged filesystem must not be silently mounted or declared recovered.
    test -f "$dir/resize.intent"
    blocked
    echo TOOL_RECOVERY_BLOCKED
fi
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''.replace('EXPECTED_HASH', expected), disks)

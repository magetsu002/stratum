# Offline expansion qualification

This experiment qualifies the kernel and filesystem operations, not a shipping
resize command. It runs only inside a disposable QEMU guest.

## Reproduce

Run `bash scripts/validate.sh`, then
`python3 experiments/cli_offline_expansion.py`. Use `--tcg` for functional
software emulation if KVM is unavailable. The host requires e2fsprogs,
util-linux and the existing experiment prerequisites. No physical disks or
host mounts are modified.

On the test host (Linux 7.2.5-1-cachyos), KVM and TCG both completed:

- Create a 128 MiB origin, 16 MiB cache, and write an 8 MiB payload.
- Cleanly close; expand the cache to 32 MiB, retaining its metadata.
- Confirm the cache reports 128 blocks of 256 KiB and read the old payload.
- Close; expand the origin to 256 MiB, recreate the unmounted cache mapping,
  check ext4, and grow ext4 through that mapping.
- Reopen; write a 144 MiB payload, close/reopen, and verify both hashes.
- Check the origin read-only and verify both hashes without the cache.
- At three deliberately incomplete manifest boundaries, confirm the
  existing CLI refuses to open and creates no loop or mapper dependencies.

Evidence: `results/offline-expansion-kvm.log` and
`results/offline-expansion-tcg.log`. These are functional tests, not
performance measurements or crash-recovery guarantees.

The first exploratory run failed because a read-only e2fsck scan did not
satisfy resize2fs's requirement for a forced filesystem check. The final
runner uses a forced check in the disposable guest before growing ext4.

## Checkpoint 2: durable intent and lifecycle exclusion

The branch now implements a stable directory-inode lock shared by all normal
lifecycle commands, while retaining the legacy manifest lock. It also provides
an internal, versioned `resize.intent` record with the volume ID and old/new
sizes. Creation uses exclusive open and file/directory fsync; a partial,
unreadable, malformed or symlink marker blocks normal lifecycle rather than
being ignored. No public resize command creates this marker yet.

Run `python3 experiments/cli_resize_journal.py` and
`python3 experiments/cli_resize_journal_crash.py` after building.
The guest-only test executable exercises intent validation, duplicate refusal,
process-exit persistence, exact-match retirement, lock contention and
fail-closed handling of invalid records. The crash runner kills the disposable
VM after durable intent creation and checks the same marker after reboot,
before any backing-size mutation. Its retirement is test-only and relies on
that controlled precondition. Normal users must not delete pending intents.

Older alpha binaries do not understand the new marker. Future resize execution
must address downgrade/concurrent older-binary exclusion before any data
mutation. The journal is immutable at this checkpoint, not a complete phase
machine. No interruption during allocation or filesystem growth is qualified.

## Checkpoint 3: retryable backing-range allocation

The guest-only C++ qualification helper opens and locks all three backing
files, checks their identity tags, ownership, sizes and reservations, verifies
Btrfs NOCOW, checks available space with the existing reserve, and rejects
active loop or mapper devices before mutation. The helper is linked only into
the guest test binary, not the shipping CLI. The test assumes exclusive control
of the fixed disposable guest paths and separate origin/cache filesystems.

It uses Linux fallocate on the exact additional range, never truncates a file,
and fsyncs each backing file before advancing. Retrying reserves the same
range, even when a partially grown file already exists. Capacity preflight
conservatively requires room for the entire delta on each retry; it can reject
a safe retry on a nearly full filesystem. Aggregate allocated-block counts are
not proof of exact extent coverage or exclusive physical allocation.

Run `python3 experiments/cli_resize_backing_crash.py` after building.
It rejects an unsafe cache file and an externally attached origin, forces a
real allocation error using a file-size limit, then simulates a durable partial
origin tail. QEMU is killed at that boundary and again after completing origin
growth, before cache growth. The final boot retries both tails twice, checks
all original image bytes and unchanged metadata/manifest hashes, checks ext4
and recovers the original payload read-only. The journal remains pending and
normal open remains blocked. Evidence: `results/resize-backing-crash.log`.

This is boundary fault injection, not a kill inside the fallocate syscall.
The inner filesystem has not grown yet; no manifest publication or intent
retirement occurs. Exact-range extent inspection, production path/dependency
validation and older-binary exclusion still need qualification before a
public command can use the helper.

## Checkpoint 4: filesystem growth and manifest publication

The fixed-path guest helper now connects backing-range reservation, a temporary
unmounted StorageSession, ext4 UUID and geometry verification, filesystem checks,
resize2fs, filesystem flush and cache-health checks. It closes the mapping before
publishing the new manifest. Publication creates a private exclusive temporary
file, copies the format marker, fsyncs the file, renames it over volume.conf,
fsyncs the directory, and verifies the published content and format marker.
The durable intent is retired only after those checks.

Run `python3 experiments/cli_resize_finish.py` after building. The runner kills
QEMU after publication but before intent retirement. The reboot verifies the
pending intent, refuses normal open, revalidates the expanded filesystem, and
retires the intent without rewriting the published manifest. It then writes a
144 MiB payload (larger than the old volume), verifies both files across
close/reopen and checks their hashes against the read-only origin.
Evidence: `results/resize-finish.log`.

This is a guest-only end-to-end transaction for a fixed 128/16 to 256/32 MiB
expansion. It does not establish arbitrary sizes or native safety. A crash
inside resize2fs, an unexpected intermediate filesystem geometry, or a stale
temporary manifest can require explicit recovery; these are not silently
accepted. The helper currently rejects nonzero e2fsck exit status, including
corrected errors. Older binaries can ignore the pending intent, so production
compatibility and exclusion remain unresolved. The test only kills after
completed publication; interruption during publication and filesystem-tool
execution, including a surviving child after parent termination, needs
separate qualification.

## Checkpoint 5: interrupted filesystem tool and staged publication

The guest runner `experiments/cli_resize_faults.py` stops publication after
the complete temporary manifest and its directory entry are flushed, before
rename. The next boot checks the staged file's exact content and format
marker before replacing it. Unexpected or incomplete staged files fail closed.

A separate disposable volume uses a guest-only LD_PRELOAD shim to stop
resize2fs after a real block-device pwrite/pwrite64 completes and is flushed.
The host terminates QEMU; the next boot checks the filesystem and retries the
transaction. Both tested faults recovered the original payload hash.
Evidence: `results/resize-faults.log`. This is not exhaustive coverage of
ext4 mutation points. An inconsistent filesystem still fails closed.

## Proposed product transaction (remaining work)

1. Require a closed, formatted volume; verify backing identities, no active
   dependencies, aligned growth, free-space reserves, and existing cache cap.
   Reject shrink and no-op requests.
2. Serialize every lifecycle command using a stable lock inode. The existing
   manifest-inode lock cannot safely protect a manifest replaced by rename.
   Define compatibility with older binaries before changing the format.
3. Durably record a versioned resize intent with original and requested sizes,
   identities and transaction phase before allocating anything. Normal
   lifecycle operations must refuse while an intent is pending.
4. Reserve and flush only the additional image ranges, preserving existing
   inode identities and NOCOW requirements. Check actual sizes and allocation
   before advancing the journal. An allocation failure must remain recoverable.
5. Establish a verified unmounted cache mapping at the target dimensions.
   Grow ext4 through the mapping, not directly behind a retained cache.
   Flush and verify filesystem identity, integrity, geometry and cache health.
6. Remove temporary dependencies, publish the updated manifest atomically
   with its format xattr preserved, fsync the file and parent directory,
   and only then retire the journal durably.
7. Resume based on verified on-disk state, not the phase field alone. Never
   automatically truncate a partially grown origin to its old size.

The experiment deliberately updates its manifest in place inside the guest;
that is not a safe production transaction. A journal does not by itself
make an interrupted resize2fs operation recoverable. Qualify process kills,
guest power cuts, partial allocation, mapping failures, metadata errors,
and interruptions during filesystem growth and manifest publication before
exposing a command. If integrity is ambiguous, fail closed and require
explicit recovery; do not promise automatic recovery from every failure.

Keep the initial scope to offline growth. No shrinking, online resizing,
cache metadata resizing, or new native capability is included.

References:
- https://docs.kernel.org/admin-guide/device-mapper/cache.html
- https://man7.org/linux/man-pages/man8/resize2fs.8.html

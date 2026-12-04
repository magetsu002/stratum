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

# Native pilot

The native executable is experimental and must be explicitly enabled at build time. Use only disposable data and administrator-controlled, separately mounted backing filesystems.

## Requirements

- ext-family or Btrfs backing filesystems; no exFAT
- Root-owned directories and ancestors that are not group or world writable
- Loaded loop, dm_cache and dm_cache_smq kernel modules
- Trusted ext4 formatter supporting root_owner and root_perms
- Real and effective UID 0 for lifecycle commands; no setuid or file capabilities

Before creating or reopening, independently confirm that both intended backing filesystems are mounted at the expected paths. Stratum does not know whether an administrator intended a different device at a mountpoint. Avoid snapshots, reflinks and external edits of active backing files. The plan includes 128 MiB metadata, a 1 GiB space reserve per filesystem and a provisional 32 GiB cache limit. Separate filesystems do not by themselves prove physical device separation.

## Example

With two suitable existing paths, an administrator can create a disposable volume for the current user:

```sh
sudo ./build/native/stratum create /mnt/bulk /mnt/fast 4G 1G \
  --owner "$(id -u):$(id -g)"
sudo ./build/native/stratum status /mnt/bulk/stratum-origin
```

Applications use `/mnt/bulk/stratum-origin/data`. The selected user owns the mounted filesystem root; backing files and the configuration remain private to root. Both backing directories must allow traversal as appropriate.

## Close and reopen

Stop applications using the volume before closing.

```sh
sudo ./build/native/stratum close /mnt/bulk/stratum-origin
sudo ./build/native/stratum open /mnt/bulk/stratum-origin
```

Never unplug either device while the mapping is active. Close the volume before unmounting the backing filesystems or shutting down. After reboot, mount both backing filesystems and load the modules before reopening. Do not run create again.

## Offline expansion preflight

The native-pilot executable can check a closed disposable volume:

```sh
sudo ./build/native/stratum resize-plan /mnt/bulk/stratum-origin 8G 2G
```

The sizes are final capacities, not increments. The command checks the volume
identity, backing permissions and allocation totals, detached dependencies,
NOCOW requirements, and free space with the reserve. It does not create a
resize intent, change the manifest or allocate more storage. Unrelated active
volumes do not block it. Successful preflight is not a guarantee that later
allocation or filesystem growth will succeed. Both actual resize commands
remain guest-only, including in the native-pilot build.

## Failure boundaries

Create refuses existing volume directories. Open never formats. An interrupted initialization may leave partial files and requires manual investigation. Do not manually activate those files.

A missing or invalid cache tier blocks normal opening. Writethrough is not a backup, and cache metadata health does not guarantee data integrity.

Origin-only recovery has been verified in isolated guests and on the native USB pilot using a read-only filesystem check and mount after the hybrid mapping has been removed. The native test simulated cache absence after a clean close, verified the original data, then restored the cache and reopened successfully. There is no automatic cache-loss recovery command. Never attach an origin image separately while its hybrid mapping is active, and never write to an independently attached origin if the old cache may later be reused.

Native USB tests have verified normal-user I/O, clean close/reopen and clean system reboot. Sudden power loss, actual HDD performance and physical SSD failure remain unverified.

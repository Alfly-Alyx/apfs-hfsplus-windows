# APFS & HFS+ for Windows

English | [Français](README.fr.md)

Windows 10/11 (x64) kernel driver for APFS, HFS+, HFSX and HFS: read, write, repair, TRIM, defragmentation, automatic
mounting, and formatting through VolFormat. GPL-2.0-only licence. Trial version: see Limits.
Structure based on Ext4Fsd; Unicode tables adapted from Linux (`fs/hfsplus`).

- `core/`: reading, writing and journal, without system calls (also compiled on Linux for the tests).
- `driver/`: the driver. `HKLM\SYSTEM\CurrentControlSet\Services\apfshfsd\Parameters`, `ReadOnly` = 1 (DWORD): nothing is written.
- `format/`: `apfshfs-format.dll`, library for VolFormat; `format/volformat/` comes from VolFormat (MIT); `format/apfs/` comes from apfsprogs (mkapfs, GPL-2.0).
- `format/commande.c`: `uapfscrypt.dll`, for the `format` command of Windows (encrypted APFS volumes).
- `outils/`: `apfshfs-disk.exe` (maintenance), the chkdsk DLLs and `apfshfs-menu.dll` (right-click); `setup/`: installer.
- `tests/`: disk images, simulated failures, and a complete test on Windows (`tests/github`, `tests/vm`).

Build: `./build.sh` (clang, mingw-w64); `ESSAI=1` adds traces and test settings, do not distribute that build.
Test on Windows: `tests/github/lancer.sh KIT_DIRECTORY` pushes only a kit to the `essais` branch, which starts one GitHub
`windows-2022` machine (free for a public repository; a few minutes).

## Format
Formatting goes through [VolFormat](https://github.com/Alfly-Alyx/VolFormat). `apfshfs-format.dll` adds APFS, APFS case-sensitive,
HFS+, HFS+ journaled, HFSX, HFSX journaled and HFS to it.
To add a format: one function that creates it, one that reads it back, and one line in `Formats[]`.

## Encrypted volumes
- **Unlock, lock**: right-click the drive, "Unlock..." or "Lock". The password is typed in the window of Windows; it is never stored, nor written to a log. It is enough: no administrator rights needed. The volume then stays open to all accounts of the PC, until it is locked, ejected, or Windows shuts down.
- **Locked**, a volume shows its name and size; opening it gives error 6002 and nothing is written to it. **Unlocked**, it can be read, written, repaired and optimized like any other.
- **Create** an encrypted APFS volume: `format X: /fs:APFSCRYPT /q /v:Name` as administrator. The password is asked twice; if lost, it cannot be recovered.
- **Encrypt an APFS volume that already has contents**: right-click the drive, then "Encrypt...", or `apfshfs-disk X: /ENCRYPT` as administrator. The password is asked twice. The volume stays usable meanwhile; unplugging it or shutting Windows down only pauses the work, which goes on once the volume is unlocked again. Until the end, macOS and older versions of this driver refuse the volume without writing to it; after that, it is an ordinary encrypted volume, which macOS opens with the password. On a disk with several volumes, one is encrypted at a time (`apfshfs-disk X:\Name /ENCRYPT`). Refused if the volume has snapshots. The free space is overwritten too, so that deleted files do not stay readable; an SSD may still keep old copies out of reach of any software.
- **APFS**: password only. A volume whose key is tied to the chip of a Mac cannot be unlocked.
- **HFS+ in CoreStorage** (external disk encrypted by an older macOS): can be unlocked, read, written and repaired; cannot be created here. The CoreStorage structures are never changed. An encrypted startup disk, a Fusion drive, a group of several disks or a conversion in progress stays closed (error 50) and nothing is written to it. Above 1 TiB, or if the map of the volume cannot be confirmed, the volume is read-only.
- **VeraCrypt**: an APFS, HFS+ or HFS volume in a container or partition already opened by VeraCrypt works as on an ordinary disk, even when unplugged. VeraCrypt does not pass TRIM on for a container in a file.
- **BitLocker** keeps areas for itself in each volume. A volume formatted from VolFormat while BitLocker protects it avoids them: a hidden, locked file (`.bitlocker-reserve`) takes these areas, and the volume is written, repaired, defragmented and trimmed like any other. An APFS, HFS+ or HFS volume copied there in another way (a disk image, for example) does not have this file: it is read-only, and repair, defragmentation and TRIM are refused. Windows cannot decrypt our volumes in place: to remove BitLocker, copy the files elsewhere, then format. The `format` command of Windows removes BitLocker by itself first.

Programs: the `FSCTL_HFSP_*` requests are described in `driver/demandes.h`.

## Compression
Files compressed by macOS are read as they are. From Windows, "Compress contents to save disk space" (Properties, Advanced) and the `compact` command
compress files on APFS and HFS+ volumes, in the format of macOS: a Mac reads them without any tool. "Decompress" gives an ordinary file back.
- **A marked folder**: new files in it are compressed, and a new folder inherits the mark. macOS does not know this mark, it only reads the files.
- **A compressed file that is changed** becomes ordinary at the first write, then is compressed again: at once if it is small, a few seconds after it is closed otherwise. Changing a large compressed file therefore first takes its full size on the disk.
- **A power cut or an unplugged disk** leaves either the old form of the file or the new one, with the same content.
- **Repair**: a damaged compressed file becomes an ordinary file that keeps every piece still readable. A lost piece (64 KB) is replaced by zeros, and the repair names the file.
- What the format does not allow: plain HFS; a file with a resource fork, which is where macOS puts the compressed content; more than 4 GB once compressed. Such files stay ordinary. A file that would not get smaller is left as it is.

## Maintenance: apfshfs-disk.exe
`apfshfs-disk X:` chooses by itself: TRIM on an SSD, defragmentation on a hard disk. `/A` analyses, `/D` defragments, `/L` trims,
`/C` checks without writing anything, `/F` repairs, `/V` gives details, `/AUTO` handles all our volumes. Messages in English, or in French on a French Windows.

Stable exit codes: 0 done or nothing to do; 1 done, all errors fixed or a few files failed; 2 volume of another format, nothing
written; 3 not done or not finished; 4 an optimization is already running on this disk (0 with `/AUTO`); 87 unknown option.
An optimization holds `Global\VolFormatOptimize-Disk<number>`, a rule shared with the other VolFormat drivers. The Windows
`defrag.exe` does not know it and refuses our volumes.

The scheduled task `\APFS-HFS+\Optimisation` runs `/AUTO` with the settings of the Windows one (`ScheduledDefrag`), and does
nothing when that one is disabled: TRIM once a month on an SSD, defragmentation from 10 % on a hard disk.
Clones, snapshots and links stay intact: a file that shares its blocks is not moved.

## chkdsk
`uapfs.dll`, `uhfs+.dll` and `uhfs.dll` export `ChkdskEx`, each for one format only; on any other volume they write nothing.
`chkdsk` reaches them through the common `uraw.dll` of VolFormat, installed by VolFormat 1.1 or later. `/f` repairs, `/x` dismounts first.

### Repair window
When a volume is damaged, Windows can offer "Scan and fix", then "Repair this drive", as it does for its own formats. It asks the driver for the state
of the volume, then loads "U" + the name of the filesystem + ".dll" from System32: that is why the installer puts the three DLLs there.
The driver also writes event 55 to the system log, once for each mount. Even a volume that is too damaged to be read is announced this way: its folders give an error, and the repair stays possible.

Nothing is announced, and the repair refuses to write, when the volume uses a feature this driver does not know (other kinds of encryption, sealed volume, Fusion, external journal, unknown option), or when an old APFS, HFS+ or HFS header is left under something else: Linux RAID or LVM, LUKS, BitLocker, NTFS, FAT, exFAT, ReFS, ext, XFS, Btrfs, F2FS, ZFS, bcache, swap... Such a leftover is not mounted either. Only known signatures and partition types can be recognized this way: before repairing a disk that Windows calls damaged, make sure that it is still an APFS or HFS+ disk.
VolFormat will use the event to show the question when Windows does not; not in a release yet.

The installer also registers `apfshfs-disk.exe` for the optional common `defrag.com` of VolFormat (draft, not published yet).

## Install
`setup/apfshfs.nsi` (NSIS) produces `ApfsHfs-setup.exe` (`/S`: silent, English or French). It installs the driver and
then, if VolFormat is missing or older than 1.1, runs `setup/volformat.ps1`: it downloads `VolFormat-setup.exe` of one fixed version published on
GitHub, compares it with the SHA-256 written in the script (`$version`, `$attendu`), and installs it silently. The formats are
added to VolFormat only if it is present at the end. Without a connection, or if the hash differs, the driver is installed
alone. Uninstalling leaves VolFormat in place, and the driver disappears at the next restart: until then, the installer refuses to install it again (code 5).
The driver starts with Windows, but not in safe mode: if startup fails, uninstall the driver there.

## Journal
A journaled HFS+ volume uses Apple's journal. The others (HFS, HFS+ without a journal) get a journal of ours, in free blocks,
described in the last sector of the volume (`OHFPLOG1`) and removed on eject. Only this driver can read it: after an unsafe
removal, plug the disk back in here first.
APFS has no journal: each commit writes a new checkpoint, and the previous one stays valid until then.

## Limits
- Tested only on Windows Server 2022 and on disk images: not on Windows 10 or 11, or a real disk. macOS 15 and 26 read the images written here without errors.
- APFS not supported: sealed (macOS system) volumes, Fusion drives. They are left untouched: nothing is written
  to them. A container with several volumes appears as one letter, with one folder per volume.
- APFS volume with snapshots: it can be written and repaired, and what the snapshots keep is never changed. If the description of
  the snapshots itself is damaged, the volume is only checked, not repaired.
- HFS+ volume not cleanly unmounted and without a usable journal: read-only until it is repaired (`apfshfs-disk X: /F`).
- An HFS wrapper that contains an HFS+ volume: check only.
- Finder aliases work like symbolic links when their target is on the same volume, even if it was moved or renamed. An alias to another
  volume or to a server stays an ordinary file, because Windows cannot tell which drive it means. Windows cannot create aliases, and
  copying an alias with Explorer copies its target.
- `cmd.exe` keeps `mklink /J` and `mklink /H` for NTFS; PowerShell `New-Item` creates junctions and hard links.
- The installer downloads a single version of VolFormat (1.1): to change it, update `$version` and `$attendu`.
- Built with mingw-w64, not with Microsoft's WDK; test signature only.

## Authors of the reused code
- Ernesto A. Fernández: APFS formatting (`format/apfs/`, from apfsprogs `mkapfs`) and the APFS Unicode tables (from linux-apfs-rw).
- Apple Inc. (LZFSE and LZVN) and Ernesto A. Fernández (LZBITMAP): decompression of files compressed by macOS (`core/lzfse/`, from linux-apfs-rw).
- Brad Boyer, Roman Zippel and the other developers of Linux `fs/hfsplus`: the HFS+ Unicode tables.
- VolFormat contributors: three files that connect the driver to VolFormat (`format/volformat/`).
- Matt Wu, Bo Brantén and the other authors of Ext4Fsd: the structure of the driver follows theirs; no code was copied.

Exact notices and licences: [NOTICE.txt](NOTICE.txt).

## Contribute
This project is open source. You may reuse it, modify it and share it. If possible, propose your changes here, with an issue
or a pull request, so that everyone benefits.

Copyright (c) 2026 APFS & HFS+ for Windows contributors. Licence: GPL-2.0-only ([LICENSE](LICENSE)). The authors of the code this project builds on are listed in [NOTICE.txt](NOTICE.txt).

Independent project, not affiliated with or endorsed by Apple Inc. Apple, Mac, macOS, Finder and FileVault are trademarks of Apple Inc.

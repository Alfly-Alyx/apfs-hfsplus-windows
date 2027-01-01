# APFS & HFS+ for Windows

English | [Français](README.fr.md)

Windows 10/11 (x64) kernel driver for APFS, HFS+, HFSX and HFS: read, write, repair, TRIM, defragmentation, automatic
mounting, and formatting through VolFormat. GPL-2.0-only licence. Trial version: see Limits.
Structure based on Ext4Fsd; Unicode tables adapted from Linux (`fs/hfsplus`).

- `core/`: reading, writing and journal, without system calls (also compiled on Linux for the tests).
- `driver/`: the driver. `HKLM\SYSTEM\CurrentControlSet\Services\apfshfsd\Parameters`, `ReadOnly` = 1 (DWORD): nothing is written.
- `format/`: `apfshfs-format.dll`, library for VolFormat; `format/volformat/` comes from VolFormat (MIT); `format/apfs/` comes from apfsprogs (mkapfs, GPL-2.0).
- `format/commande.c`: `uapfscrypt.dll`, for the `format` command of Windows (encrypted APFS volumes).
- `outils/`: `apfshfs-disk.exe` (maintenance), the chkdsk DLLs `apfshfs-menu.dll` (right-click) and `optimisation.ps1` (scheduled tasks).
- `tests/`: disk images, simulated failures, and a complete test on Windows (`tests/github`, `tests/vm`).

Build: `./build.sh` (clang, mingw-w64, Python 3); `ESSAI=1` adds traces and test settings, do not distribute that build.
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
- **BitLocker** keeps areas for itself in each volume. A volume formatted from VolFormat while BitLocker protects it avoids them: a hidden, locked file (`.bitlocker-reserve`) takes these areas, and the volume is written, repaired, defragmented and trimmed like any other. An APFS, HFS+ or HFS volume copied there in another way (a disk image, for example) does not have this file: it is read-only, and repair, defragmentation and TRIM are refused. Windows cannot decrypt such a volume in place: to remove BitLocker, copy the files elsewhere, then format. The `format` command of Windows removes BitLocker by itself first.
- **Turn BitLocker on for a volume that already has contents**: right-click the drive, then "Turn on BitLocker...", or `apfshfs-disk X: /BITLOCKER` as administrator, which opens the window of Windows; `apfshfs-disk X: /BITLOCKER command` runs that command instead (`manage-bde -on X: ...`, for example). Windows offers BitLocker only on its own formats: until it has started, the driver shows it a first sector that looks like NTFS, and puts the real one back right after, or at the next mount after a cut. Keep the recovery key: this driver never sees it. **Back up the disk first**, and read the limits at the end of this page. Exit codes: 0 BitLocker has started; 2 volume of another format; 3 not started, nothing changed; 87 wrong command.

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

## Resize a volume
Right-click the drive, then "Resize...", or `apfshfs-disk X: /RESIZE` as administrator: it shows the current, smallest and largest sizes, then asks for the new one.
`/RESIZE:500G` does it at once (`M`, `G`, `T` or `MAX`; a number alone is in MB). The partition and the volume change together; the files stay in place or are moved.

- Close the files of the drive first: it is locked during the work, and nothing starts if one is still open. A damaged volume is refused: repair it first with `/F`.
- To grow, the unallocated space must come right after the partition. Shrinking leaves the freed space unallocated.
- A power cut or an unplugged disk does not lose files: plug the disk back in, then run the same command again to finish. After such a cut on HFS+, macOS may ask for a small repair.
- Disk Management ("Extend Volume...", "Shrink Volume...") and `diskpart` (`extend`, `shrink`) also work on APFS and HFS+ volumes, with files open. Windows only does this for formats it knows by name: two of its services, `vds.exe` and `defragsvc`, and no other program, are therefore told that the format is NTFS, so Disk Management may show that name. They refuse plain HFS and everything refused below: use the right-click menu. Nor do they see a volume in a GPT partition of an Apple type, as on a disk prepared by a Mac: the right-click menu does resize it. While a volume shrinks, programs wait until its files have been moved. `Resize-Partition` refuses.
- Plain HFS cannot grow beyond a limit set when it was formatted (65,535 blocks); the partition then grows alone. It can always shrink.
- APFS with snapshots, or with a volume that is still locked: it cannot shrink.
- BitLocker: shrinking works with the command and the right-click; Disk Management refuses. Growing is refused, before anything is written: Windows does not finish encrypting the added space, and the volume could be lost once locked again. BitLocker To Go is refused both ways.
- VeraCrypt: grow the container first with VeraCrypt Expander, then use `/RESIZE:MAX` on the opened volume. Shrinking changes the volume, not its container.
- Refused: HFS+ in CoreStorage, because macOS no longer recognized such a volume in our tests once its size had changed; sealed volumes, Fusion drives, an encryption in progress, dynamic disks, logical drives of an MBR disk.

## chkdsk
`uapfs.dll`, `uhfs+.dll` and `uhfs.dll` export `ChkdskEx`, each for one format only; on any other volume they write nothing.
`chkdsk` reaches them through the common `uraw.dll` of VolFormat, installed by VolFormat 1.1 or later. `/f` repairs, `/x` dismounts first.

### Repair window
When a volume is damaged, Windows can offer "Scan and fix", then "Repair this drive", as it does for its own formats. It asks the driver for the state
of the volume, then loads "U" + the name of the filesystem + ".dll" from System32: that is why the three DLLs go there.
Windows only looks when a disk arrives. When damage is found later, while the disk is in use, the driver therefore tells it that the media left and came back, once for each mount; the scheduled task `\APFS-HFS+\Alerte` does the same
15 seconds after a logon, for a damaged disk that is already plugged in. The volume stays mounted and open files stay open, but Explorer closes its folders of that disk. On HFS+ and HFS, the damage is also noted on the disk, as macOS does:
at the next mount, the volume is read-only until it is repaired. APFS has no place for this note.
The driver also writes event 55 to the system log, once for each mount. Even a volume that is too damaged to be read is announced this way: its folders give an error, and the repair stays possible.

Nothing is announced, and the repair refuses to write, when the volume uses a feature this driver does not know (other kinds of encryption, sealed volume, Fusion, external journal, unknown option), or when an old APFS, HFS+ or HFS header is left under something else: Linux RAID or LVM, LUKS, BitLocker, NTFS, FAT, exFAT, ReFS, ext, XFS, Btrfs, F2FS, ZFS, bcache, swap... Such a leftover is not mounted either. Only known signatures and partition types can be recognized this way: before repairing a disk that Windows calls damaged, make sure that it is still an APFS or HFS+ disk.

### defrag
`defrag X:` works with our disks only if a future version of VolFormat is installed: it will install its common `defrag.com` by default, which calls `apfshfs-disk.exe`. VolFormat 1.1 does not have it. Step 7 of the installation already registers `apfshfs-disk.exe` for it; until then, use `apfshfs-disk X:` or the scheduled task.

## Install
There is no installer: the files are put in place by hand, with the commands below. Windows 10 or 11, 64-bit (x64). The driver is only test-signed: install it on a test machine, never on a PC in use.

1. Disable Secure Boot in the firmware settings, then allow test signing: `bcdedit /set testsigning on` as administrator, and restart. Without this, step 3 ends with error 577 and Windows does not load the driver.
2. Put these files in one folder: `apfshfsd.sys`, `uapfs.dll`, `uhfs+.dll`, `uhfs.dll`, `uapfscrypt.dll`, `apfshfs-disk.exe`, `apfshfs-menu.dll`, `apfshfs-format.dll` (made by `build.sh`; the `.sys` must then be signed), `format/enregistrer.cmd`, `outils/optimisation.ps1`, `LICENSE` and `NOTICE.txt`. Open PowerShell as administrator in that folder.
3. The driver and its files:

```powershell
$p = "$env:ProgramFiles\ApfsHfs"; $s = "$env:SystemRoot\System32"
Get-ChildItem | Unblock-File
New-Item $p -ItemType Directory -Force | Out-Null
Copy-Item apfshfsd.sys "$s\drivers"
Copy-Item uapfs.dll, uhfs+.dll, uhfs.dll, uapfscrypt.dll $s
Copy-Item apfshfs-disk.exe, apfshfs-menu.dll, apfshfs-format.dll, enregistrer.cmd, optimisation.ps1, LICENSE, NOTICE.txt $p
sc.exe create apfshfsd type= filesys start= system binPath= System32\drivers\apfshfsd.sys DisplayName= "APFS & HFS+ for Windows"
sc.exe start apfshfsd
```

   Unplug disks that were already plugged in, then plug them back in. The driver starts with Windows, but not in safe mode: if startup fails, uninstall it there.
4. Text of event 55 (damaged volume) in the Event Viewer:

```powershell
$k = 'HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\System\apfshfsd'
New-Item $k -Force | Out-Null
New-ItemProperty $k EventMessageFile -PropertyType ExpandString -Value '%SystemRoot%\System32\IoLogMsg.dll' | Out-Null
New-ItemProperty $k TypesSupported -PropertyType DWord -Value 7 | Out-Null
```

5. "Unlock...", "Lock" and "Encrypt..." when a drive is right-clicked:

```powershell
$m = '{5D1C0F6B-8A3E-4C57-9B1D-2E7F4A6C9035}'; $k = "HKLM:\SOFTWARE\Classes\CLSID\$m"
New-Item $k -Value 'APFS & HFS+ for Windows' -Force | Out-Null
New-Item "$k\InprocServer32" -Value "$env:ProgramFiles\ApfsHfs\apfshfs-menu.dll" -Force | Out-Null
New-ItemProperty "$k\InprocServer32" ThreadingModel -Value Apartment | Out-Null
New-Item HKLM:\SOFTWARE\Classes\Drive\shellex\ContextMenuHandlers\ApfsHfs -Value $m -Force | Out-Null
```

6. Automatic optimization, and the notice of a damaged disk at logon:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$env:ProgramFiles\ApfsHfs\optimisation.ps1" -Dossier "$env:ProgramFiles\ApfsHfs"
```

7. Formatting, `chkdsk` and `defrag`: install [VolFormat](https://github.com/Alfly-Alyx/VolFormat) 1.1 or later, then add our formats to it:

```powershell
& "$env:ProgramFiles\ApfsHfs\enregistrer.cmd"
$disk = "$env:ProgramFiles\ApfsHfs\apfshfs-disk.exe"
foreach ($f in @('APFS', 'uapfs.dll', '32:4E585342'),
               @('HFS+', 'uhfs+.dll', '1024:482B0004 1024:48580005 1024:4244+1148:482B'),
               @('HFS', 'uhfs.dll', '1024:4244+1148!482B+1148!4858')) {
    $k = "HKLM:\SOFTWARE\VolFormat\Checkers\$($f[0])"
    New-Item $k -Force | Out-Null
    $v = @{ Library = "$env:SystemRoot\System32\$($f[1])"; Signatures = $f[2]; OptimizeProgram = $disk
            OptimizeArguments = '%1'; OptimizeAnalyze = '%1 /A'; OptimizeDefrag = '%1 /D'; OptimizeTrim = '%1 /L' }
    foreach ($n in $v.Keys) { New-ItemProperty $k $n -Value $v[$n] | Out-Null }
}
```

Steps 4 to 7 are optional: without them, the disks are still read and written.

### Update or uninstall
A filesystem driver cannot be unloaded: it goes away at the next restart. To update, uninstall, restart, then install the new version.

1. In PowerShell as administrator. VolFormat stays: other drivers may use it.

```powershell
$p = "$env:ProgramFiles\ApfsHfs"
& "$p\enregistrer.cmd" retirer
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$p\optimisation.ps1" -Retirer
sc.exe delete apfshfsd
Remove-Item -Recurse -ErrorAction SilentlyContinue -LiteralPath 'HKLM:\SOFTWARE\Classes\Drive\shellex\ContextMenuHandlers\ApfsHfs',
    'HKLM:\SOFTWARE\Classes\CLSID\{5D1C0F6B-8A3E-4C57-9B1D-2E7F4A6C9035}', 'HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\System\apfshfsd',
    'HKLM:\SOFTWARE\VolFormat\Checkers\APFS', 'HKLM:\SOFTWARE\VolFormat\Checkers\HFS+', 'HKLM:\SOFTWARE\VolFormat\Checkers\HFS'
```

2. Restart, then remove the files:

```powershell
$s = "$env:SystemRoot\System32"
Remove-Item "$s\drivers\apfshfsd.sys", "$s\uapfs.dll", "$s\uhfs+.dll", "$s\uhfs.dll", "$s\uapfscrypt.dll"
Remove-Item "$env:ProgramFiles\ApfsHfs" -Recurse
```

## Journal
A journaled HFS+ volume uses Apple's journal. The others (HFS, HFS+ without a journal) get a journal of ours, in free blocks,
described in the last sector of the volume (`OHFPLOG1`) and removed on eject. Only this driver can read it: after an unsafe
removal, plug the disk back in here first.
APFS has no journal: each commit writes a new checkpoint, and the previous one stays valid until then.

## Known bugs and limits
- Tested only on Windows Server 2022 and 2025, and on disk images: not on Windows 10 or 11, or a real disk. macOS 15 and 26 read the images written here without errors.
- Windows Server never asks about a damaged disk: only the notice sent by the driver was checked there, not the window of Windows 10 or 11. There is no question if the volume is too damaged to be recognized, or if the `Alerte` task is disabled and the disk was already plugged in at logon.
- Encrypting an APFS volume that already has contents: refused if it has snapshots. Decrypting it, or changing its password, is not possible here yet. If the power is cut at the very moment the volume is unmounted for the first time afterwards, macOS may refuse it until it has been connected to Windows once more; nothing is lost.
- Turning on BitLocker on a volume that already has contents:
  - refused on a volume encrypted by APFS or CoreStorage, on a damaged or read-only volume, and on an old bootable HFS disk whose boot sector is in use;
  - no "Turn on BitLocker..." entry on Windows Home, which does not have that window;
  - some free space is needed: BitLocker keeps its own files in `System Volume Information`. They are locked, and macOS sees them too;
  - Macs cannot open a disk protected by BitLocker. PCs without this driver ask for the password, then find no known format: do not let them format the disk;
  - known in Windows itself, seen with another driver: after a power cut during the encryption, Windows can stay on its logo at the next start until the disk is unplugged.
- APFS not supported: sealed (macOS system) volumes, Fusion drives. They are left untouched: nothing is written
  to them. A container with several volumes appears as one letter, with one folder per volume.
- APFS volume with snapshots: it can be written and repaired, and what the snapshots keep is never changed. If the description of
  the snapshots itself is damaged, the volume is only checked, not repaired.
- HFS+ volume not cleanly unmounted and without a usable journal: read-only until it is repaired (`apfshfs-disk X: /F`).
- HFS+ without a journal, or HFS, filled by another system so that less than 16 KB is free in one piece: no room for our journal until something is deleted. An unsafe removal during that first deletion leaves a volume to repair, and the repair may refuse for lack of room.
- Files marked read-only, or locked in the Finder, are protected as on NTFS. A locked folder is not: Windows does not show its lock and can delete it.
- If Windows runs out of memory, mounting, locking and dismounting can fail with an error; nothing is lost, try again.
- An HFS wrapper that contains an HFS+ volume: check only.
- Finder aliases work like symbolic links when their target is on the same volume, even if it was moved or renamed. An alias to another
  volume or to a server stays an ordinary file, because Windows cannot tell which drive it means. Windows cannot create aliases, and
  copying an alias with Explorer copies its target.
- HFS+ folders with several names (directory hard links, as Time Machine makes them): each name appears as a link to the one shared
  folder, kept in the hidden folder `.HFS+ Private Directory Data` at the root. Its contents are read and written through any name.
  Windows cannot create such a name, delete it, or move it to another folder: only macOS maintains what joins the names together. What is deleted inside the folder disappears from every name.
- `cmd.exe` keeps `mklink /J` and `mklink /H` for NTFS; PowerShell `New-Item` creates junctions and hard links.
- `diskpart` does not manage the volume of a partition that carries an Apple type, as Macs create them: no letter change, no formatting there. `Set-Partition` (PowerShell) and `format` do. Formatted as NTFS, FAT32 or exFAT, such a partition gets no letter at the next plug-in until its type is changed too: `Set-Partition -DriveLetter X -GptType '{ebd0a0a2-b9e5-4433-87c0-68b6b72699c7}'`.
- Extended attributes of macOS (Finder tags, for example) are kept with the file, but can neither be seen nor changed from Windows.
- If a card is swapped for another one in its reader while a volume is in use, the driver sees it and stops writing. In a VeraCrypt volume it cannot: VeraCrypt never reports the change. Dismount the VeraCrypt volume before removing the card.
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

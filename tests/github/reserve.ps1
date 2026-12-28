# Ecrire sous BitLocker : nos formats y laissent un fichier qui prend les zones de BitLocker. Trois formats, sous BitLocker et, avec Server 2022,
# sous BitLocker To Go (2025 ne cree plus ces volumes).
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs, uint drapeaux) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = drapeaux, Volume = vol, FileSystem = fs, Label = "Non", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
Add-Type @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Abime {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    static uint B4(byte[] b, int o) { return (uint)(b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]); }
    static long B2(byte[] b, int o) { return b[o] << 8 | b[o + 1]; }
    /* Efface ce qui mene aux fichiers : les tables d'objets d'APFS, l'en-tete du catalogue de HFS+ et HFS. Aucun fichier n'est perdu, mais rien n'est plus lisible. */
    public static string Faire(string d) {
        const int L = 1 << 20; var b = new byte[L]; var zero = new byte[4096]; int n, m, fait = 0;
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000u, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) {
            for (int i = 0; !DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 20) return "verrou " + Marshal.GetLastWin32Error(); System.Threading.Thread.Sleep(250); }
            DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero);
            if (!ReadFile(h, b, L, out n, IntPtr.Zero)) return "lecture " + Marshal.GetLastWin32Error();
            if (B4(b, 32) != 0x4E585342) {
                long at = B2(b, 1024) == 0x4244 ? B2(b, 1024 + 0x1c) * 512 + B2(b, 1024 + 0x96) * B4(b, 1024 + 0x14) : (long)B4(b, 1024 + 288) * B4(b, 1024 + 40), bloc = at & ~4095L;
                var t = new byte[4096]; SetFilePointerEx(h, bloc, IntPtr.Zero, 0); if (!ReadFile(h, t, 4096, out n, IntPtr.Zero)) return "lecture du catalogue";
                Array.Clear(t, (int)(at - bloc), 512); SetFilePointerEx(h, bloc, IntPtr.Zero, 0); return WriteFile(h, t, 4096, out m, IntPtr.Zero) ? "abime" : "ecriture " + Marshal.GetLastWin32Error();
            }
            for (long at = 0; n > 0; at += n, SetFilePointerEx(h, at, IntPtr.Zero, 0)) {
                if (at > 0 && (!ReadFile(h, b, L, out n, IntPtr.Zero) || n == 0)) break;
                for (int x = at == 0 ? 4096 : 0; x + 4096 <= n; x += 4096) if (b[x + 24] == 11 && b[x + 25] == 0 && b[x + 27] == 0x40) { SetFilePointerEx(h, at + x, IntPtr.Zero, 0); if (WriteFile(h, zero, 4096, out m, IntPtr.Zero)) fait++; }
            }
        }
        return fait > 0 ? "abime" : "table introuvable";
    }
}
'@
. Installer
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $mo = 128; $garde = 'P:\.bitlocker-reserve'
function Refuse($geste) { try { & $geste; 'accepte' } catch { 'refuse' } }
function Faux($h) { "$($h.Count -gt 20) $(@($h.Keys | Where-Object { -not (Test-Path $_) -or (Hache $_) -ne $h[$_] }).Count)" }
function Deverrouiller { Unlock-BitLocker -MountPoint 'P:' -Password $mot -ErrorAction Stop | Out-Null; Start-Sleep 2; "$((Get-BitLockerVolume 'P:').LockStatus)" }
function Remplir($h, $graine, $combien) {      # jusqu'au dernier bloc si $combien est grand
    foreach ($taille in 3000000, 70000, 4096) { for ($i = 0; $i -lt $combien; $i++) { $graine++; $f = "P:\d$($graine % 7)\$graine.bin"; try { [IO.File]::WriteAllBytes($f, (Octets $taille $graine)); $h[$f] = Hache $f } catch { Remove-Item $f -Force -ErrorAction SilentlyContinue; break } } }
}
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   $($r.ExitCode)"
$m = "Zz9-$([guid]::NewGuid())"; $mot = ConvertTo-SecureString $m -AsPlainText -Force
$cles = @($false); if ([Environment]::OSVersion.Version.Build -lt 26100) { $cles += $true }
foreach ($togo in $cles) { foreach ($f in 'APFS', 'HFS+ journaled', 'HFS') {
    $t = "$f$(if ($togo) { ', To Go' })"; Note "== $t"; $t0 = Get-Date
    @("create vdisk file=C:\essai\p.vhdx maximum=$($mo + 20) type=expandable", 'attach vdisk', "create partition primary size=$mo", 'assign letter=P') | Set-Content C:\essai\d.txt -Encoding ascii
    diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Format-Volume -DriveLetter P -FileSystem $(if ($togo) { 'FAT32' } else { 'NTFS' }) -Confirm:$false | Out-Null
    if ($togo) {
        $w = Get-CimInstance -Namespace root/CIMV2/Security/MicrosoftVolumeEncryption -ClassName Win32_EncryptableVolume -Filter "DriveLetter='P:'"
        $codes = @((Invoke-CimMethod -InputObject $w -MethodName PrepareVolume -Arguments @{ DiscoveryVolumeType = 'FAT32'; ForceEncryptionType = [uint32]0 }).ReturnValue)
        $codes += (Invoke-CimMethod -InputObject $w -MethodName ProtectKeyWithPassphrase -Arguments @{ FriendlyName = 'essai'; PassPhrase = $m }).ReturnValue
        $codes += (Invoke-CimMethod -InputObject $w -MethodName Encrypt -Arguments @{ EncryptionMethod = [uint32]6; EncryptionFlags = [uint32]1 }).ReturnValue
        Voir "$t : volume prepare" { ($codes | ForEach-Object { '{0:X8}' -f $_ }) -join ' ' } '00000000 00000000 00000000'
    } else { Enable-BitLocker -MountPoint 'P:' -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null }
    for ($i = 0; $i -lt 90 -and (Get-BitLockerVolume 'P:').VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
    Voir "$t : formatage complet" { '{0:X}' -f [Fmt]::Faire($dll, '\??\P:', $f, 0) } '0'
    Voir "$t : formatage rapide par-dessus" { '{0:X}' -f [Fmt]::Faire($dll, '\??\P:', $f, 1) } '0'
    Voir "$t : toujours sous BitLocker" { "$((Get-BitLockerVolume 'P:').VolumeStatus)" } 'FullyEncrypted'
    Voir "$t : ouvert en ecriture" { [Cle]::Infos('P:\') -notmatch 'lecture seule' }
    Voir "$t : fichier reserve, cache" { "$([IO.File]::GetAttributes($garde))" -match 'Hidden' }; Note "   $((Get-Item $garde -Force).Length) octets reserves"
    Voir "$t : effacer le fichier reserve" { Refuse { [IO.File]::SetAttributes($garde, 'Normal'); [IO.File]::Delete($garde) } } 'refuse'
    Voir "$t : le renommer" { Refuse { [IO.File]::Move($garde, 'P:\autre') } } 'refuse'
    Voir "$t : y ecrire" { Refuse { [IO.File]::WriteAllText($garde, 'x') } } 'refuse'
    0..6 | ForEach-Object { New-Item -ItemType Directory "P:\d$_" | Out-Null }
    $h = @{}; Remplir $h 0 1000; Voir "$t : rempli" { Faux $h } 'True 0'; Note "   $($h.Count) fichiers, $((Get-PSDrive P).Free) octets libres"
    $k = @($h.Keys | Sort-Object); for ($i = 0; $i -lt $k.Count; $i += 2) { Remove-Item $k[$i]; $h.Remove($k[$i]) }
    Voir "$t : vidage" { Write-VolumeCache P } ''
    Voir "$t : TRIM" { [Cle]::Trim('P:') } 'fait True'; Voir "$t : relu apres TRIM" { Faux $h } 'True 0'
    Remplir $h 1000 9
    Lancer "$Kit\apfshfs-disk.exe" 'P: /D'; Voir "$t : defragmentation" { $script:code } 0; Voir "$t : relu apres defragmentation" { Faux $h } 'True 0'
    Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir "$t : volume sain" { $script:code } 0
    Voir "$t : verrouille" { (Lock-BitLocker -MountPoint 'P:' -ForceDismount -ErrorAction Stop).LockStatus } 'Locked'
    Voir "$t : deverrouille" { Deverrouiller } 'Unlocked'; Voir "$t : relu" { Faux $h } 'True 0'
    # Debranche pendant des ecritures : ce qui etait vide sur le disque doit rester.
    Remplir $h 2000 3; Write-VolumeCache P; $x = [IO.File]::Open('P:\d0\en-cours', 'Create'); $x.Write((Octets 900000 5), 0, 900000)
    Disque 'p' 'detach vdisk' | Out-Null; try { $x.Close() } catch { }; Disque 'p' 'attach vdisk' | Out-Null; Start-Sleep 2
    Voir "$t : deverrouille apres debranchement" { Deverrouiller } 'Unlocked'; Voir "$t : relu apres debranchement" { Faux $h } 'True 0'
    Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir "$t : sain apres debranchement" { $script:code } 0
    Voir "$t : aucun evenement 55" { Evenements $t0 } 0
    Voir "$t : abimer" { [Abime]::Faire('P:') } 'abime'; Start-Sleep 1
    Voir "$t : abime, rien de lisible" { Test-Path 'P:\d1' } $false
    Lancer "$Kit\apfshfs-disk.exe" 'P: /F'; Voir "$t : repare" { $script:code } 1
    Voir "$t : relu apres reparation" { Faux $h } 'True 0'; Voir "$t : ecriture apres reparation" { Creer 'P:\apres.txt' } 'ecrit'
    Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir "$t : sain apres reparation" { $script:code } 0
    Voir "$t : verrouille, deverrouille" { Lock-BitLocker -MountPoint 'P:' -ForceDismount -ErrorAction Stop | Out-Null; Deverrouiller } 'Unlocked'; Voir "$t : relu a la fin" { Faux $h } 'True 0'
    Disque 'p' 'detach vdisk' | Out-Null; Remove-Item C:\essai\p.vhdx -Force
} }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

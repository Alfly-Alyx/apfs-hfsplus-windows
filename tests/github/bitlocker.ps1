# Volumes APFS, HFS+ et HFS sous BitLocker : le driver n'y ecrit rien, ne les annonce pas abimes ; reparation, defragmentation, TRIM et
# formatage refuses. Vrai BitLocker de Windows. Nos formats y sont copies depuis un autre disque, puisque le formatage est refuse.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\fenetres.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = "Non", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Brut {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    /* Copie un volume sur un autre de meme taille. Rend "refuses differents (places)". BitLocker rend des zeros dans ses zones reservees, et y perd les ecritures sans erreur. */
    public static string Copier(string de, string vers) {
        const int L = 65536; var b = new byte[L]; var r = new byte[L]; int n; long at = 0, refus = 0, faux = 0; string ou = "";
        using (var a = CreateFile(@"\\.\" + de, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) using (var z = CreateFile(@"\\.\" + vers, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (a.IsInvalid || z.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
            for (int i = 0; !DeviceIoControl(a, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 20) return "verrou de la source " + Marshal.GetLastWin32Error(); System.Threading.Thread.Sleep(250); }
            for (int i = 0; !DeviceIoControl(z, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 20) return "verrou " + Marshal.GetLastWin32Error(); System.Threading.Thread.Sleep(250); }
            DeviceIoControl(z, 0x90020, null, 0, null, 0, out n, IntPtr.Zero);
            for (; ReadFile(a, b, L, out n, IntPtr.Zero) && n > 0; at += n) {
                int m, k = n; SetFilePointerEx(z, at, IntPtr.Zero, 0); if (!WriteFile(z, b, k, out m, IntPtr.Zero)) refus++;
                SetFilePointerEx(z, at, IntPtr.Zero, 0); ReadFile(z, r, k, out m, IntPtr.Zero);
                for (int i = 0; i < k; i += 4096) { bool d = false; for (int x = i; x < i + 4096 && x < k && !d; x++) d = b[x] != r[x]; if (d) { faux++; if (faux < 6) ou += " " + (at + i); } }
            }
        }
        return refus + " " + faux + ou;
    }
}
'@
. Installer
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
function Parts($n, $lettres, $mo) {     # un disque, une partition de $mo Mo par lettre ; U: plus petite, car APFS se sert de son dernier bloc, que BitLocker garde pour lui dans P:
    $c = @("create vdisk file=C:\essai\$n.vhdx maximum=$($mo * $lettres.Count + 20) type=expandable", 'attach vdisk')
    foreach ($l in $lettres) { $c += "create partition primary size=$(if ($l -eq 'U') { $mo - 1 } else { $mo })"; $c += "assign letter=$l" }
    $c | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
}
function Remplir($d) {
    New-Item -ItemType Directory "$d\d" | Out-Null
    1..12 | ForEach-Object { [IO.File]::WriteAllBytes("$d\d\$_.bin", (Octets (7000 * $_) $_)) }
    (1..12 | ForEach-Object { Hache "$d\d\$_.bin" }) -join ' '
}
function Lu($d) { (1..12 | ForEach-Object { Hache "$d\d\$_.bin" }) -join ' ' }
function Remonter($n) { Disque $n 'detach vdisk' | Out-Null; Disque $n 'attach vdisk' | Out-Null; Start-Sleep 2 }
# Tout ce qui doit etre refuse, et rien d'ecrit.
function Protege($d, $fs, $hache, $debut, $entier, $sain) {
    Voir "${fs} : lecture seule" { [Cle]::Infos("$d\") -match 'lecture seule' }
    if ($entier) { Voir "${fs} : contenu lu" { Lu $d } $hache }
    $avant = [Cle]::Disque($d, '')
    Voir "${fs} : ecriture refusee" { Creer "$d\non.txt" } 'refuse 19'
    Voir "${fs} : pas annonce abime" { [Cle]::Sale($d) } 0
    Voir "${fs} : TRIM refuse" { [Cle]::Trim($d) } 'erreur 19'
    Lancer "$Kit\apfshfs-disk.exe" "$d /D"; Voir "${fs} : defragmentation refusee" { $script:code } 3
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; if ($sain) { Voir "${fs} : verification seule permise, volume sain" { $script:code } 0 }
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "${fs} : reparation refusee, et le message le dit" { $script:code -ne 0 -and $script:sortie -match 'BitLocker' }
    Voir "${fs} : formatage refuse" { '{0:X8}' -f [Fmt]::Faire($dll, "\??\$d", $fs) } '80310039'
    Voir "${fs} : rien n'a change sur le disque" { [Cle]::Disque($d, '') } $avant
    Voir "${fs} : aucun evenement 55" { Evenements $debut } 0
}
$types = [ordered]@{ 'APFS' = 'P:'; 'HFS+ journaled' = 'Q:'; 'HFS' = 'R:' }

Note '== vrai BitLocker'
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Note "   $($r.ExitCode) ; redemarrage : $($r.RestartNeeded)"
Note "   fvevol : $(sc.exe query fvevol | Out-String | ForEach-Object { $_ -replace '\s+', ' ' })"
Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   BDESVC : $((Get-Service BDESVC -ErrorAction SilentlyContinue).Status)"
$mo = 128; Parts 'v' @('P', 'Q', 'R') $mo; Parts 's' @('U', 'V', 'W') $mo
$m = "Zz9-$([guid]::NewGuid())"; $mot = ConvertTo-SecureString $m -AsPlainText -Force; $source = @{ 'P:' = 'U:'; 'Q:' = 'V:'; 'R:' = 'W:' }; $vrais = 0; $h = @{}; $entiers = @{}; $sains = @{}
foreach ($f in $types.Keys) {
    $d = $types[$f]; $u = $source[$d]
    Format-Volume -DriveLetter $d[0] -FileSystem NTFS -Confirm:$false | Out-Null
    try { Enable-BitLocker -MountPoint $d -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -ErrorAction Stop -WarningAction SilentlyContinue | Out-Null } catch { Note "   $d : $($_.Exception.Message)"; continue }
    for ($i = 0; $i -lt 60 -and (Get-BitLockerVolume $d).VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
    Note "   $d $((Get-BitLockerVolume $d).VolumeStatus) $((Get-BitLockerVolume $d).EncryptionPercentage) %"; $vrais++
    Voir "BitLocker, formater $f : refuse" { '{0:X8}' -f [Fmt]::Faire($dll, "\??\$d", $f) } '80310039'
    Voir "$f sur l'autre disque" { [Fmt]::Faire($dll, "\??\$u", $f) } 0; $h[$d] = Remplir $u
    Voir "vider $u" { Write-VolumeCache $u[0] } ''
    # Un bloc tombe dans une zone de BitLocker est perdu : ecrire encore deplace les structures d'APFS, et l'on recommence.
    for ($k = 0; $k -lt 8; $k++) {
        $c = [Brut]::Copier($u, $d); Note "   copie vers $d (refuses, differents, places) : $c"; $entiers[$d] = $c -eq '0 0' -or ($f -ne 'APFS' -and $c -eq "0 1 $(1MB * $mo - 4096)"); $sains[$d] = $c -eq '0 0'
        if ($entiers[$d] -or $f -ne 'APFS') { break }
        1..(3 + $k) | ForEach-Object { [IO.File]::WriteAllBytes("$u\plus$_.bin", (Octets (90000 * $_) $_)) }; Write-VolumeCache $u[0]
    }
    # Le dernier bloc du volume est aussi a BitLocker : HFS et HFS+ n'y ont que la copie de leur en-tete.
    Voir "$f : copie possible" { $entiers[$d] }
}
if ($vrais -eq 3) {
    $t0 = Get-Date; Remonter 'v'
    foreach ($f in $types.Keys) {
        $d = $types[$f]; Voir "$d deverrouille" { (Unlock-BitLocker -MountPoint $d -Password $mot).LockStatus } 'Unlocked'; Start-Sleep 1
        Protege $d $f $h[$d] $t0 $entiers[$d] $sains[$d]
        Voir "$d verrouille de nouveau" { (Lock-BitLocker -MountPoint $d -ForceDismount).LockStatus } 'Locked'
    }
    # La commande format de Windows retire elle-meme BitLocker d'abord, comme pour NTFS.
    Unlock-BitLocker -MountPoint 'P:' -Password $mot | Out-Null; Start-Sleep 1
    Voir 'commande format sur un volume BitLocker' { Formater 'P: /fs:APFSCRYPT /q /v:Apres /y' @('un deux', 'un deux') } 0
    Voir 'BitLocker retire, volume APFS chiffre' { "$([Cle]::Infos('P:\') -replace ' lecture seule', '') $([Cle]::Etat('P:')) $([Cle]::Ouvrir('P:\', 'un deux')) $([Cle]::Infos('P:\'))" } 'APFS Apres 1 0 fait APFS Apres'
} else { Voir 'BitLocker disponible sur cette machine' { $false } }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

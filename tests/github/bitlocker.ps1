# Volumes APFS, HFS+ et HFS copies sous BitLocker, donc sans le fichier qui prend ses zones : le driver n'y ecrit rien, ne les annonce pas
# abimes ; reparation, defragmentation et TRIM refuses. Les formater les rend ordinaires (reserve.ps1). $togo, donne par togo.ps1 : BitLocker To Go. Vrai BitLocker de Windows. Nos formats y sont copies depuis un autre disque.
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
    /* Octets 3 a 10 du premier secteur de la partition, lus sous BitLocker, par le disque physique. */
    public static string Marque(string d) {
        var o = new byte[32]; var b = new byte[4096]; int n;
        using (var h = CreateFile(@"\\.\" + d, 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (!DeviceIoControl(h, 0x560000, null, 0, o, 32, out n, IntPtr.Zero)) return "etendues " + Marshal.GetLastWin32Error();
        using (var p = CreateFile(@"\\.\PhysicalDrive" + BitConverter.ToInt32(o, 8), 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { SetFilePointerEx(p, BitConverter.ToInt64(o, 16), IntPtr.Zero, 0); return ReadFile(p, b, 4096, out n, IntPtr.Zero) ? System.Text.Encoding.ASCII.GetString(b, 3, 8) : "lecture " + Marshal.GetLastWin32Error(); }
    }
    /* Copie un volume sur un autre de meme taille. Rend "refuses differents (places)". BitLocker rend des zeros dans ses zones reservees, et y perd les ecritures sans erreur. */
    public static string Copier(string de, string vers) {
        const int L = 1 << 20; var b = new byte[L]; var r = new byte[L]; var t = new byte[4096]; int n; long at = 0, refus = 0, faux = 0; string ou = "";
        using (var a = CreateFile(@"\\.\" + de, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) using (var z = CreateFile(@"\\.\" + vers, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (a.IsInvalid || z.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
            for (int i = 0; !DeviceIoControl(a, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 20) return "verrou de la source " + Marshal.GetLastWin32Error(); System.Threading.Thread.Sleep(250); }
            for (int i = 0; !DeviceIoControl(z, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 20) return "verrou " + Marshal.GetLastWin32Error(); System.Threading.Thread.Sleep(250); }
            DeviceIoControl(z, 0x90020, null, 0, null, 0, out n, IntPtr.Zero);
            foreach (var h in new[] { a, z }) DeviceIoControl(h, 0x90083, null, 0, null, 0, out n, IntPtr.Zero);     /* jusqu'au dernier secteur, au-dela de ce que NTFS se compte */
            /* Par morceaux de 1 Mio, puis bloc par bloc dans un morceau refuse ou different : une ecriture qui traverse une zone perd aussi sa fin. */
            for (; ReadFile(a, b, L, out n, IntPtr.Zero) && n > 0; at += n) {
                int m; SetFilePointerEx(z, at, IntPtr.Zero, 0); bool bon = WriteFile(z, b, n, out m, IntPtr.Zero);
                SetFilePointerEx(z, at, IntPtr.Zero, 0); bon = ReadFile(z, r, n, out m, IntPtr.Zero) && bon; for (int i = 0; bon && i < n; i++) bon = b[i] == r[i];
                for (int x = 0; !bon && x < n; x += 4096) {
                    int k = Math.Min(4096, n - x); bool d = false; Array.Copy(b, x, t, 0, k); SetFilePointerEx(z, at + x, IntPtr.Zero, 0); if (!WriteFile(z, t, k, out m, IntPtr.Zero)) refus++;
                    SetFilePointerEx(z, at + x, IntPtr.Zero, 0); if (!ReadFile(z, t, k, out m, IntPtr.Zero)) d = true; for (int i = 0; i < k && !d; i++) d = b[x + i] != t[i]; if (d) { faux++; if (faux < 6) ou += " " + (at + x); }
                }
            }
        }
        return refus + " " + faux + ou;
    }
}
'@
. Installer
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
function Parts($n, $lettres, $mo) {     # un disque, une partition de $mo Mo par lettre
    $c = @("create vdisk file=C:\essai\$n.vhdx maximum=$($mo * $lettres.Count + 20) type=expandable", 'attach vdisk')
    foreach ($l in $lettres) { $c += "create partition primary size=$mo"; $c += "assign letter=$l" }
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
function Protege($d, $fs, $hache, $debut, $entier) {
    Voir "${fs} : lecture seule" { [Cle]::Infos("$d\") -match 'lecture seule' }
    if ($entier) { Voir "${fs} : contenu lu" { Lu $d } $hache }
    $avant = [Cle]::Disque($d, '')
    Voir "${fs} : ecriture refusee" { Creer "$d\non.txt" } 'refuse 19'
    Voir "${fs} : pas annonce abime" { [Cle]::Sale($d) } 0
    Voir "${fs} : TRIM refuse" { [Cle]::Trim($d) } 'erreur 19'
    Lancer "$Kit\apfshfs-disk.exe" "$d /D"; Voir "${fs} : defragmentation refusee" { $script:code } 3
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; if ($entier) { Voir "${fs} : verification seule permise, volume sain" { $script:code } 0 }
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "${fs} : reparation refusee, et le message le dit" { $script:code -ne 0 -and $script:sortie -match 'BitLocker' }
    Voir "${fs} : rien n'a change sur le disque" { [Cle]::Disque($d, '') } $avant
    Voir "${fs} : aucun evenement 55" { Evenements $debut } 0
}
$types = [ordered]@{ 'APFS' = 'P:'; 'HFS+ journaled' = 'Q:'; 'HFS' = 'R:' }

Note '== vrai BitLocker'
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Note "   $($r.ExitCode) ; redemarrage : $($r.RestartNeeded)"
Note "   fvevol : $(sc.exe query fvevol | Out-String | ForEach-Object { $_ -replace '\s+', ' ' })"
Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   BDESVC : $((Get-Service BDESVC -ErrorAction SilentlyContinue).Status)"
$mo = 128; Parts 'v' @('P', 'Q', 'R') $mo; Parts 's' @('U', 'V', 'W') $mo
$m = "Zz9-$([guid]::NewGuid())"; $mot = ConvertTo-SecureString $m -AsPlainText -Force; $source = @{ 'P:' = 'U:'; 'Q:' = 'V:'; 'R:' = 'W:' }; $vrais = 0; $h = @{}; $entiers = @{}
foreach ($f in $types.Keys) {
    $d = $types[$f]; $u = $source[$d]
    Format-Volume -DriveLetter $d[0] -FileSystem $(if ($togo) { 'FAT32' } else { 'NTFS' }) -Confirm:$false | Out-Null
    if ($togo) {        # Enable-BitLocker ne sait pas demander le petit volume FAT32 de lecture de BitLocker To Go
        $w = Get-CimInstance -Namespace root/CIMV2/Security/MicrosoftVolumeEncryption -ClassName Win32_EncryptableVolume -Filter "DriveLetter='$d'"
        $codes = @((Invoke-CimMethod -InputObject $w -MethodName PrepareVolume -Arguments @{ DiscoveryVolumeType = 'FAT32'; ForceEncryptionType = [uint32]0 }).ReturnValue)
        $codes += (Invoke-CimMethod -InputObject $w -MethodName ProtectKeyWithPassphrase -Arguments @{ FriendlyName = 'essai'; PassPhrase = $m }).ReturnValue
        $codes += (Invoke-CimMethod -InputObject $w -MethodName Encrypt -Arguments @{ EncryptionMethod = [uint32]6; EncryptionFlags = [uint32]1 }).ReturnValue
        Note "   $d BitLocker To Go : $(($codes | ForEach-Object { '{0:X8}' -f $_ }) -join ' ')"; if ($codes | Where-Object { $_ }) { continue }
    } else {
        try { Enable-BitLocker -MountPoint $d -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -ErrorAction Stop -WarningAction SilentlyContinue | Out-Null } catch { Note "   $d : $($_.Exception.Message)"; continue }
    }
    for ($i = 0; $i -lt 60 -and (Get-BitLockerVolume $d).VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
    Note "   $d $((Get-BitLockerVolume $d).VolumeStatus) $((Get-BitLockerVolume $d).EncryptionPercentage) %"; $vrais++
    Voir "$d, marque de BitLocker sur le disque" { [Brut]::Marque($d) } $(if ($togo) { 'MSWIN4.1' } else { '-FVE-FS-' })
    Voir "$f sur l'autre disque" { [Fmt]::Faire($dll, "\??\$u", $f) } 0; $h[$d] = Remplir $u
    Voir "vider $u" { Write-VolumeCache $u[0] } ''
    # Un bloc tombe dans une zone de BitLocker est perdu : ecrire encore deplace les structures d'APFS, et l'on recommence.
    for ($k = 0; $k -lt 8; $k++) {
        $c = [Brut]::Copier($u, $d); Note "   copie vers $d (refuses, differents, places) : $c"; $entiers[$d] = $c -eq '0 0'
        if ($entiers[$d] -or $f -ne 'APFS') { break }
        1..(3 + $k) | ForEach-Object { [IO.File]::WriteAllBytes("$u\plus$_.bin", (Octets (90000 * $_) $_)) }; Write-VolumeCache $u[0]
    }
    if (-not $togo) { Voir "$f : copie possible" { $entiers[$d] } }        # les zones de BitLocker To Go font plus de 5 Mo : des fichiers y tombent
}
if ($vrais -eq 3) {
    $t0 = Get-Date; Remonter 'v'
    foreach ($f in $types.Keys) {
        $d = $types[$f]; Voir "$d deverrouille" { (Unlock-BitLocker -MountPoint $d -Password $mot).LockStatus } 'Unlocked'; Start-Sleep 1
        Protege $d $f $h[$d] $t0 $entiers[$d]
        Voir "$f : formater ce volume" { [Fmt]::Faire($dll, "\??\$d", $f) } 0; Voir "$f : ouvert en ecriture" { [Cle]::Infos("$d\") -notmatch 'lecture seule' }
        Voir "$d verrouille de nouveau" { (Lock-BitLocker -MountPoint $d -ForceDismount).LockStatus } 'Locked'
    }
    # La commande format de Windows retire elle-meme BitLocker d'abord, comme pour NTFS.
    Unlock-BitLocker -MountPoint 'P:' -Password $mot | Out-Null; Start-Sleep 1
    Voir 'commande format sur un volume BitLocker' { Formater 'P: /fs:APFSCRYPT /q /v:Apres /y' @('un deux', 'un deux') } 0
    Voir 'BitLocker retire, volume APFS chiffre' { "$([Cle]::Infos('P:\') -replace ' lecture seule', '') $([Cle]::Etat('P:')) $([Cle]::Ouvrir('P:\', 'un deux')) $([Cle]::Infos('P:\'))" } 'APFS Apres 1 0 fait APFS Apres'
} else { Voir 'BitLocker disponible sur cette machine' { $false } }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

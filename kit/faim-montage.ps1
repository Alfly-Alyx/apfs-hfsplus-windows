# Memoire refusee pendant un montage (kit ESSAI, valeur FaimApres : demandes acceptees avant de refuser toutes les autres). Le montage doit etre refuse,
# ou etre exactement le montage normal : memes zones de BitLocker, meme protection en ecriture. Puis le formatage et la reparation quand le disque
# ne repond pas : rien ne doit etre ecrit.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
foreach ($q in @('ras-bord.ps1', 0), @('faim.ps1', 1), @('demonter.ps1', 1)) {
    $source = [IO.File]::ReadAllText("$Kit\$($q[0])"); $a = -1; for ($i = 0; $i -le $q[1]; $i++) { $a = $source.IndexOf("Add-Type @'", $a + 1) }; $a += 11; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
}
Add-Type @'
using System; using System.IO; using System.Text; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32; using Microsoft.Win32.SafeHandles;
public static class Mf {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool GetVolumeInformation(string r, StringBuilder n, int nl, out uint serie, out uint max, out uint f, StringBuilder fs, int fl);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    const string Cle = "HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Services\\apfshfsd";
    static SafeFileHandle seul;
    public static void Apres(int n) { Registry.SetValue(Cle, "FaimApres", n, RegistryValueKind.DWord); Thread.Sleep(250); }
    public static void Oublier() { using (var k = Registry.LocalMachine.OpenSubKey("SYSTEM\\CurrentControlSet\\Services\\apfshfsd\\Trace", true)) k.DeleteValue("montage", false); }
    public static int Montage() { object o = Registry.GetValue(Cle + "\\Trace", "montage", -1); return o == null ? -1 : (int)o; }
    /* Nom du format, ou l'erreur. */
    public static string Nom(string d) { var n = new StringBuilder(64); var l = new StringBuilder(300); uint a, b, c; return GetVolumeInformation(d + "\\", l, 300, out a, out b, out c, n, 64) ? n.ToString() : "erreur " + Marshal.GetLastWin32Error(); }
    public static int Demonter(string d) { using (var h = CreateFile("\\\\.\\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { int n; if (h.IsInvalid) return -Marshal.GetLastWin32Error(); return DeviceIoControl(h, 0x90020, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error(); } }
    /* Volume ouvert avant que la memoire manque. */
    public static int DemonterSansMemoire(string d) { using (var h = CreateFile("\\\\.\\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { int n; if (h.IsInvalid) return -Marshal.GetLastWin32Error(); Faim_(100); try { return DeviceIoControl(h, 0x90020, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error(); } finally { Faim_(0); } } }
    static void Faim_(int v) { Registry.SetValue("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Services\\apfshfsd", "Faim", v, RegistryValueKind.DWord); Thread.Sleep(400); }
    /* Le disque physique pour nous seuls : toute autre ouverture recoit une erreur. */
    public static int Prendre(int disque) { seul = CreateFile("\\\\.\\PhysicalDrive" + disque, 0x80000000, 0, IntPtr.Zero, 3, 0, IntPtr.Zero); if (seul.IsInvalid) return Marshal.GetLastWin32Error(); using (var h = CreateFile("\\\\.\\PhysicalDrive" + disque, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return h.IsInvalid ? 0 : -1; }
    public static void Rendre() { seul.Dispose(); }
}
'@
. Poser
New-Item HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -Force | Out-Null
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $t0 = Get-Date
@('create vdisk file=C:\essai\m.vhdx maximum=620 type=expandable', 'attach vdisk', 'convert gpt') + ('P', 'Q', 'R', 'S', 'T' | ForEach-Object { 'create partition primary size=100'; "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   BitLocker : $($r.ExitCode)"
$mot = ConvertTo-SecureString "Zz9-$([guid]::NewGuid())" -AsPlainText -Force; $sous = @()
foreach ($l in 'R', 'T') {
    Format-Volume -DriveLetter $l -FileSystem NTFS -Confirm:$false | Out-Null; Enable-BitLocker -MountPoint "${l}:" -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null
    for ($i = 0; $i -lt 60 -and (Get-BitLockerVolume "${l}:").VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }; Note "   ${l}: $((Get-BitLockerVolume "${l}:").VolumeStatus)"
}
$tous = @('P', 'APFS', 0), @('Q', 'HFS+ journaled', 0), @('S', 'HFS', 0), @('R', 'HFS+', 4), @('T', 'APFS', 4); $hasard = New-Object Random 11
foreach ($c in $tous) {
    $l, $f, $z = $c; $d = "${l}:"; $quoi = if ($z) { "$f sous BitLocker" } else { $f }; Note "== $quoi"; Voir "$quoi formate" { [Ras]::Formater($dll, "\??\$d", $f) } 0; [Faim]::Debut()
    $null = [Faim]::Insister("$d\t", 30); [Mf]::Oublier(); $null = [Mf]::Demonter($d); $null = Test-Path "$d\t"; $bon = [Mf]::Montage(); Voir "$quoi : zones connues, ecriture permise" { $bon -band 0x7ff } (0x400 + $z)
    $refus = 0; $montes = 0; $faux = 0; $dit = @{}
    for ($tour = 0; $tour -lt 30; $tour++) {
        $n = 1 + $hasard.Next($(if ($tour % 2) { 200 } else { 60 })); $e = [Mf]::Demonter($d); if ($e) { $faux++; Note "   demontage : $e" }
        [Mf]::Oublier(); [Mf]::Apres($n); $nom = [Mf]::Nom($d); $m = [Mf]::Montage(); [Mf]::Apres(0); $dit[$nom]++
        if ($m -eq -1) { $refus++ } elseif ($m -eq $bon) { $montes++ } else { $faux++; Note "   apres $n demandes : montage $m au lieu de $bon" }
        $ok = ''; for ($i = 0; $i -lt 20; $i++) { $ok = [Faim]::Insister("$d\t", 1); if ($ok -eq '1 acceptes, 0 refuses') { break }; Start-Sleep -Milliseconds 500 }
        if ($i) { $dit["revenu apres $i essais"]++ }; if ($ok -ne '1 acceptes, 0 refuses') { $faux++; Note "   apres $n demandes, memoire revenue : $ok, $([Mf]::Nom($d))" }
    }
    Note "   $refus montages refuses, $montes montages faits ; reponses : $(($dit.Keys | ForEach-Object { "$_ : $($dit[$_])" }) -join ', ')"
    Voir "$quoi : refuse, ou exactement le montage normal ; puis ecriture de nouveau possible" { $faux } 0
    Voir "$quoi : des montages ont ete refuses" { $refus -gt 3 }
    Voir "$quoi : contenus" { [Faim]::Relire() } '0'
    # Plus de dix secondes sans memoire : le demontage est refuse, rien n'est perdu.
    Note "   $([Faim]::Ecrire("$d\t", 40))"; [Faim]::Fermer(); $s = Get-Date; $e = [Mf]::DemonterSansMemoire($d)
    Note "   demontage sans memoire : $e, apres $([int]((Get-Date) - $s).TotalSeconds) s"; Voir "$quoi : demontage refuse faute de memoire" { $e -in 1450, 8, 1453 }
    Voir "$quoi : le volume continue" { [Faim]::Insister("$d\t", 5) } '5 acceptes, 0 refuses'
    Voir "$quoi : demontage ensuite" { [Mf]::Demonter($d) } 0; Voir "$quoi : contenus" { [Faim]::Relire() } '0'
    [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$quoi : volume sain" { $script:code } 0
}
Note '== le disque ne repond pas a la question sur BitLocker'
foreach ($l in 'P', 'R') {
    $d = "${l}:"; $p = Get-Partition -DriveLetter $l; $null = [Mf]::Demonter($d); $un = [De]::Disque($p.DiskNumber, $p.Offset, $p.Size); $seul = [Mf]::Prendre($p.DiskNumber)
    if ($seul) { Note "   $d disque pas pris pour nous seuls ($seul) : essai impossible"; try { [Mf]::Rendre() } catch { }; continue }
    $e = [Ras]::Formater($dll, "\??\$d", 'HFS+'); Lancer "$Kit\apfshfs-disk.exe" "$d /F"; $g = $script:code; [Mf]::Rendre(); Note "   $d formatage $e, reparation $g"
    Voir "$d formatage et reparation refuses" { $e -ne 0 -and $g -ne 0 }; Voir "$d rien d'ecrit" { [De]::Disque($p.DiskNumber, $p.Offset, $p.Size) } $un
}
Voir 'aucun evenement 55' { Evenements $t0 } 0
Voir 'aucune ecriture perdue annoncee par Windows' { @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 50, 57, 140, 137; StartTime = $t0 } -ErrorAction SilentlyContinue | ForEach-Object { Note "   $($_.Id) $($_.Message -replace '\s+', ' ')"; $_ }).Count } 0
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

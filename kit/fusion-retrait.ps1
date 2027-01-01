# Retire et remet sans cesse le disque lent d'un Fusion Drive pendant qu'un programme lit ses fichiers (kit de fusion.ps1).
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\fenetres.ps1"
function Racines { @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 2) }) }
function Mettre($n) { Disque $n 'attach vdisk' | Out-Null }
function Oter($n) { Disque $n 'detach vdisk' | Out-Null }
function Attendre($oui, [scriptblock]$quoi) { for ($i = 0; $i -lt 40; $i++) { if ([bool](& $quoi) -eq $oui) { return $true }; Start-Sleep -Milliseconds 250 }; $false }
# Le disque lent n'a ni lettre ni nom de volume : Windows ne le montre que par ce chemin.
function Volume($n) { $x = (Get-DiskImage "C:\essai\$n.vhdx").Number; "Harddisk${x}Partition$((Get-Partition -DiskNumber $x | Where-Object { $_.Type -ne 'Reserved' } | Select-Object -First 1).PartitionNumber)" }
tar -xf "$Kit\fusion.tgz" -C C:\essai
$sommes = @{}; Get-Content C:\essai\sommes.txt | ForEach-Object { $a, $b = $_ -split ' '; $sommes[$a] = $b }
function Exact($sous, $liste) { $n = @(Get-Content "C:\essai\$liste" -Encoding UTF8).Count; Voir "contenu exact, $sous" { [Cle]::Liste("$d\$sous", "C:\essai\$liste", './') } "$n 0" }
function Ouvre { [Cle]::Ouvrir("\\.\$d", 'fusion-TEST') }
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Brut {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    public static string Copier(string v, string f, long taille) {
        using (var h = CreateFile(@"\\.\" + v, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) return "erreur " + Marshal.GetLastWin32Error();
            using (var e = new FileStream(h, FileAccess.Read, 1)) using (var s = File.Create(f)) { var b = new byte[1 << 20]; int n; long t = 0; while (t < taille && (n = e.Read(b, 0, (int)Math.Min(b.Length, taille - t))) > 0) { s.Write(b, 0, n); t += n; } return t == taille ? "fait" : "court " + t; } } }
}
'@
function Copie($n, $f) { [Brut]::Copier((Volume $n), "C:\essai\$f", $tailles[$n]) }
$x = [IO.File]::ReadAllText("$Kit\arrachage.ps1"); $i = $x.IndexOf("@'"); Add-Type $x.Substring($i + 2, $x.IndexOf("`n'@", $i) - $i - 2)       # classe Ecrivain
$tailles = @{ fus1 = 419430400; fus2 = 2097152000 }
. Poser
$t0 = Get-Date; $avant = Racines
function Nouvelles { @(Racines | Where-Object { $_ -notin $avant }) }

Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Tenu {      /* memoire du noyau a l'etiquette du driver : blocs, octets */
    [DllImport("ntdll")] static extern int NtQuerySystemInformation(int c, IntPtr b, int l, out int n);
    public static long[] Voir() {
        int n, l = 4 << 20; IntPtr b = Marshal.AllocHGlobal(l); var r = new long[2];
        if (NtQuerySystemInformation(22, b, l, out n) != 0) r[0] = -1; else for (int i = 0, k = Marshal.ReadInt32(b); i < k; i++) { IntPtr p = b + 8 + 40 * i; if (Marshal.ReadInt32(p) != 0x70534648) continue;
            r[0] = (long)(uint)Marshal.ReadInt32(p, 4) - (uint)Marshal.ReadInt32(p, 8) + (uint)Marshal.ReadInt32(p, 24) - (uint)Marshal.ReadInt32(p, 28); r[1] = Marshal.ReadInt64(p, 16) + Marshal.ReadInt64(p, 32); }
        Marshal.FreeHGlobal(b); return r;
    }
}
'@
function Tenu { Start-Sleep -Seconds 5; [Tenu]::Voir() }
# Un tour pour rien, puis ce que le driver tient sans aucun de ses volumes.
Mettre fus1; Attendre $true { @(Nouvelles).Count } | Out-Null; $d = @(Nouvelles)[0]; Mettre fus2; $null = Attendre $true { (Lister $d) -is [int] }
$null = [IO.File]::ReadAllBytes("$d\Fusion\d\gros10.bin"); Oter fus2; Oter fus1; $null = Attendre $false { @(Nouvelles).Count }; $m0 = Tenu
Mettre fus1; Attendre $true { @(Nouvelles).Count } | Out-Null; $d = @(Nouvelles)[0]
Mettre fus2; $null = Attendre $true { (Lister $d) -is [int] }
$lecteur = Start-Job { param($d) while ($true) { foreach ($f in 10..15) { try { $b = [IO.File]::ReadAllBytes("$d\Fusion\d\gros$f.bin") } catch { } } } } -ArgumentList $d
$fin = (Get-Date).AddMinutes(9); for ($k = 0; (Get-Date) -lt $fin; $k++) { if ($k % 20 -eq 0) { Note "   $k retraits" }
    Start-Sleep -Milliseconds (100 + 170 * ($k % 13)); Oter fus2
    if (-not (Attendre $true { (Lister $d) -eq 'erreur 50' })) { Voir "retrait $k" { Lister $d } 'erreur 50' }
    Mettre fus2
    if (-not (Attendre $true { (Lister $d) -is [int] })) { Voir "retour $k" { Lister $d } 'un nombre' }
}
Stop-Job $lecteur; Remove-Job $lecteur -Force
Exact Fusion f.txt; $mm = Tenu        # preuve que la mesure voit le driver
Oter fus2; Oter fus1; $null = Attendre $false { @(Nouvelles).Count }; $m1 = Tenu
Note "   memoire du driver sans volume : $($m0[0]) blocs et $($m0[1]) octets avant, $($mm[0]) avec le volume, $($m1[0]) et $($m1[1]) apres"
Voir 'memoire rendue' { $mm[0] -gt 0 -and $m0[0] -ge 0 -and $m1[0] - $m0[0] -lt 20 }
Voir 'au moins 50 retraits' { $k -ge 50 }
Note "FIN : $script:rate echec(s), $k retraits"
exit [Math]::Min($script:rate, 1)

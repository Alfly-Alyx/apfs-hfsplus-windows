# Essai du driver sur un Fusion Drive : un conteneur APFS cree par macOS sur deux disques, ici fus1.vhdx (rapide) et fus2.vhdx (lent).
# Le kit contient alors fusion.tgz : ces deux disques ; f.txt et k.txt, empreintes calculees par macOS des fichiers de ses volumes Fusion et Coffre
# (chiffre, mot de passe fusion-TEST) ; sale1.vhdx et sale2.vhdx, le meme conteneur debranche en marche, et s.txt ; sommes.txt ; delta.py ;
# abi1, abj1 et abk1.vhdx : fus1, sale1 et fus1 abimes, le dernier au point de ne plus se monter.
# A la fin, ce que Windows a change est rendu dans le journal (retour.tgz), pour etre verifie ailleurs et relu par macOS.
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
Copy-Item C:\essai\fus2.vhdx C:\essai\neuf2.vhdx; Copy-Item C:\essai\sale2.vhdx C:\essai\abj2.vhdx
foreach ($n in 'fus1', 'fus2') { Mettre $n; Start-Sleep 3; Voir "copie de $n, sans le driver" { Copie $n "$n.avant" } 'fait'; Oter $n }
. Poser
$t0 = Get-Date; $avant = Racines
function Nouvelles { @(Racines | Where-Object { $_ -notin $avant }) }

Note '== disque rapide seul'
Mettre fus1; Attendre $true { @(Nouvelles).Count } | Out-Null; $d = @(Nouvelles)[0]
Voir 'une lettre' { @(Nouvelles).Count } 1
Voir 'reconnu' { [Cle]::Infos("$d\") -match '^APFS' }
Voir 'contenu refuse, pas vide' { Lister $d } 'erreur 50'
Voir 'creation refusee' { (Creer "$d\x.txt") -match '^refuse' }
Voir 'pas annonce abime' { [Cle]::Sale($d) } '0'

Note '== les deux disques'
Mettre fus2
Voir 'le contenu apparait sans rien demander' { Attendre $true { (Lister $d) -is [int] } }
Note "   $([Cle]::Infos("$d\"))"
Voir 'volume modifiable' { [Cle]::Infos("$d\") -match '^APFS .*(?<!lecture seule)$' }
Start-Sleep 3
Voir 'pas de lettre pour le disque lent' { @(Nouvelles).Count } 1
Exact Fusion f.txt
Voir 'volume chiffre ferme' { Lister "$d\Coffre" } 'erreur 6002'
Voir 'mauvais mot de passe' { [Cle]::Ouvrir("\\.\$d", 'non') } 'erreur 86'
Voir 'mot de passe' { Ouvre } 'fait'
Exact Coffre k.txt
Voir 'taille des deux disques' { $i = [IO.DriveInfo]::new($d); "$([int]($i.TotalSize / 1MB)) $($i.AvailableFreeSpace -gt 0 -and $i.AvailableFreeSpace -lt $i.TotalSize)" } '2400 True'
Voir 'pas annonce abime' { [Cle]::Sale($d) } '0'

Note '== ecriture'
$neufs = New-Object Collections.Generic.List[string]
function Garder($sous, $nom, $octets) { [IO.File]::WriteAllBytes("C:\essai\ref", $octets); $script:neufs.Add("$((Hache C:\essai\ref).ToLower())  ./$sous/$nom") }
function Texte($n, $graine) { $l = [Text.Encoding]::ASCII.GetBytes("ligne ecrite par Windows, graine $graine`n"); $b = [byte[]]::new($n); for ($i = 0; $i -lt $n; $i += $l.Length) { [Array]::Copy($l, 0, $b, $i, [Math]::Min($l.Length, $n - $i)) }; , $b }
foreach ($sous in 'Fusion', 'Coffre') {
    $r = "$d\$sous"; $gros = if ($sous -eq 'Fusion') { 60000001 } else { 3000001 }
    Voir "$sous : dossiers et 200 petits fichiers" { [IO.Directory]::CreateDirectory("$r\win\a\b") | Out-Null; 0..199 | ForEach-Object { [IO.File]::WriteAllText("$r\win\a\p$_.txt", "petit $_") }; [IO.Directory]::GetFiles("$r\win\a").Count } 200
    0..199 | ForEach-Object { Garder $sous "win/a/p$_.txt" ([Text.Encoding]::ASCII.GetBytes("petit $_")) }
    $t = Texte $gros 1; Voir "$sous : grand fichier" { [IO.File]::WriteAllBytes("$r\win\gros", $t); Hache "$r\win\gros" } $(Garder $sous 'win/gros' $t; Hache C:\essai\ref)
    Voir "$sous : sans le cache de Windows" { [Cle]::Direct("$r\win\direct", 2097152, 65536) } 'fait'
    Voir "$sous : au milieu d'un fichier de macOS, copie d'abord" { [IO.File]::Copy("$r\mots.txt", "$r\win\mots"); $f = [IO.File]::Open("$r\win\mots", 'Open', 'ReadWrite'); $f.Position = 100001; $f.Write([byte[]](1..200), 0, 200); $f.SetLength(900000); $f.Close(); $x = [IO.File]::ReadAllBytes("$r\win\mots"); $y = [IO.File]::ReadAllBytes("$r\mots.txt"); "$($x.Length) $($x[100001]) $($x[100200]) $($x[100201] -eq $y[100201])" } '900000 1 200 True'
    Garder $sous 'win/mots' ([IO.File]::ReadAllBytes("$r\win\mots"))
    Voir "$sous : projection en ecriture" { [IO.File]::WriteAllBytes("$r\win\proj", (Texte 1000000 2)); $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile("$r\win\proj"); $a = $m.CreateViewAccessor(); for ($i = 0; $i -lt 1000000; $i += 50021) { $a.Write($i, [byte]7) }; $a.Flush(); $a.Dispose(); $m.Dispose(); $x = [IO.File]::ReadAllBytes("$r\win\proj"); "$($x[50021]) $($x[50022] -ne 7)" } '7 True'
    Garder $sous 'win/proj' ([IO.File]::ReadAllBytes("$r\win\proj"))
    Voir "$sous : renommer, supprimer" { [IO.File]::Move("$r\win\direct", "$r\win\a\b\direct2"); [IO.File]::Delete("$r\win\a\b\direct2"); [IO.File]::Exists("$r\win\direct") -or [IO.File]::Exists("$r\win\a\b\direct2") } 'False'
}
$neufs | Set-Content C:\essai\neufs.txt -Encoding ascii
function Neufs { Voir 'fichiers ecrits par Windows : exacts' { [Cle]::Liste($d, 'C:\essai\neufs.txt', './') } "$($neufs.Count) 0" }
Neufs; Exact Fusion f.txt; Exact Coffre k.txt
foreach ($o in '/C', '/F') { Lancer "$Kit\apfshfs-disk.exe" "$d $o"; Voir "verification $o" { $script:code } 0; Voir 'contenu rendu' { Attendre $true { (Lister $d) -is [int] } }; Voir 'toujours ouvert' { (Lister "$d\Coffre") -is [int] } }
Lancer "$Kit\apfshfs-disk.exe" "$d /D"; Voir 'defragmentation' { $script:code } 0
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'optimisation automatique' { $script:code } 0
Neufs

Note '== retrait du disque lent, fichiers en cours de lecture'
$lecteur = Start-Job { param($d) while ($true) { foreach ($f in 10..15) { try { $b = [IO.File]::ReadAllBytes("$d\Fusion\d\gros$f.bin") } catch { } } } } -ArgumentList $d
for ($k = 0; $k -lt 6; $k++) {
    Start-Sleep -Milliseconds (300 + 400 * $k); Oter fus2
    if (-not (Attendre $true { (Lister $d) -eq 'erreur 50' })) { Voir "retrait $k" { Lister $d } 'erreur 50' }
    Mettre fus2
    if (-not (Attendre $true { (Lister $d) -is [int] })) { Voir "retour $k" { Lister $d } 'un nombre' }
}
Stop-Job $lecteur; Remove-Job $lecteur -Force
Exact Fusion f.txt

Note '== disques arraches pendant une ecriture'
foreach ($n in 'fus2', 'fus1') { foreach ($mode in 'direct', 'vide', 'cache') { foreach ($sous in 'Fusion', 'Coffre') {
    $null = Ouvre; $e = [Ecrivain]::new("$d\$sous\arr.bin", $mode); Start-Sleep -Milliseconds 1300; $av = $e.Annonces; Oter $n; $e.Attendre(8000) | Out-Null; Start-Sleep 1
    Mettre $n; Attendre $true { @(Nouvelles).Count } | Out-Null; $d = @(Nouvelles)[0]; Attendre $true { (Lister $d) -is [int] } | Out-Null; $null = Ouvre
    $vu = [Ecrivain]::Presents("$d\$sous\arr.bin"); Note "   $n, $mode, $sous : $($e.Annonces) blocs annonces ($av avant), $vu presents, fin : $($e.Fin)"
    if ($mode -ne 'cache') { Voir "$n arrache, $mode, $sous : rien d'annonce n'est perdu" { $vu -ge $e.Annonces -and $e.Annonces -gt 0 } }
    [IO.File]::Delete("$d\$sous\arr.bin")
} } }
Neufs; Exact Fusion f.txt; Exact Coffre k.txt
Voir 'pas annonce abime' { [Cle]::Sale($d) } '0'

Note '== disque lent verrouille ou ejecte'
$v = '\\.\' + (Volume fus2); Note "   $v"; $f = [IO.File]::Open("$d\Fusion\mots.txt", 'Open', 'Read', 'Read')
Add-Type 'using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles; public static class Verrou {
  [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
  [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
  static SafeFileHandle h; public static string Prendre(string v) { int n; h = CreateFile(v, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
    if (DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero)) return "pris"; string r = "erreur " + Marshal.GetLastWin32Error(); h.Dispose(); return r; }
  public static void Rendre() { h.Dispose(); } }'
Voir 'verrou refuse : un fichier est ouvert' { [Verrou]::Prendre($v) } 'erreur 5'
Voir 'fichier ouvert toujours lisible' { $b = [byte[]]::new(100); $f.Read($b, 0, 100) } 100
$f.Close()
[IO.File]::WriteAllText("$d\Fusion\juste-avant.txt", 'garde')
Voir 'verrou pris' { for ($i = 0; $i -lt 10; $i++) { $r = [Verrou]::Prendre($v); if ($r -eq 'pris') { break }; Start-Sleep 1 }; $r } 'pris'
Voir 'contenu referme pendant le verrou' { Lister $d } 'erreur 50'
[Verrou]::Rendre()
Voir 'contenu rendu apres le verrou' { Attendre $true { (Lister $d) -is [int] } }
Voir 'ecrit juste avant le verrou' { [IO.File]::ReadAllText("$d\Fusion\juste-avant.txt") } 'garde'

Note '== disque rapide retire, puis remis'
Oter fus1; Start-Sleep 3
Voir 'plus de lettre' { @(Nouvelles).Count } 0
Voir 'disque lent seul : reconnu' { [Cle]::Infos("$($v -replace '^....', '\\?\')\") -match '^APFS' }
Mettre fus1; Attendre $true { @(Nouvelles).Count } | Out-Null; $d = @(Nouvelles)[0]
Voir 'contenu revenu' { Attendre $true { (Lister $d) -is [int] } }
Voir 'mot de passe' { Ouvre } 'fait'
Neufs; Exact Fusion f.txt; Exact Coffre k.txt
[IO.File]::WriteAllText("$d\Fusion\fin.txt", 'fin'); Oter fus1; Oter fus2

Note '== debranche en marche par un Mac : les donnees en attente sont rangees, meme si le disque repart pendant ce temps'
function Deux { Mettre sale1; Mettre sale2; Attendre $true { @(Nouvelles).Count } | Out-Null; $script:d = @(Nouvelles)[0]; Attendre $true { (Lister $d) -is [int] } }
foreach ($k in 1..6) {
    Mettre sale1; Disque sale2 'attach vdisk' | Out-Null; Start-Sleep -Milliseconds (60 * $k * $k); $n = @('sale2', 'sale1')[$k % 2]; Oter $n
    Oter @('sale1', 'sale2')[$k % 2]; Start-Sleep 1
}
Voir 'contenu apres six departs' { Deux } $true
Exact Fusion s.txt
Voir 'volume modifiable' { [Cle]::Infos("$d\") -match '^APFS .*(?<!lecture seule)$' }
[IO.File]::WriteAllText("$d\Fusion\apres.txt", 'garde'); [IO.File]::AppendAllText("$d\Fusion\mots.txt", 'fin')
Voir 'pas annonce abime' { [Cle]::Sale($d) } '0'
Start-Sleep 10; Oter sale2; Oter sale1; Start-Sleep 1
Voir 'remis' { Deux } $true
Voir 'ecrit dix secondes avant le retrait' { Test-Path "$d\Fusion\apres.txt" }
[IO.File]::Delete("$d\Fusion\apres.txt")
Oter sale2; Oter sale1
Voir 'aucun evenement 55' { Evenements $t0 } 0

Note '== disques abimes : annonces, repares, relus'
Copy-Item C:\essai\neuf2.vhdx C:\essai\abi2.vhdx; Rename-Item C:\essai\neuf2.vhdx abk2.vhdx
# Trop abime pour etre monte, le volume chiffre ne peut pas etre deverrouille : l'outil demande lui-meme le mot de passe.
function Controler($arg) {
    if ($n -ne 'abk' -or $repare) { Lancer "$Kit\apfshfs-disk.exe" $arg; return $script:code }
    $x = Start-Process "$Kit\apfshfs-disk.exe" $arg -PassThru -NoNewWindow -RedirectStandardOutput C:\essai\s.txt; $null = $x.Handle
    [Console]::WriteLine("   $(Saisir 'fusion-TEST')"); if (-not $x.WaitForExit(60000)) { $x.Kill(); return 'trop long' }
    [Console]::WriteLine("   $((Get-Content C:\essai\s.txt -Raw) -replace "`0", '' -replace '\s+', ' ')"); $x.ExitCode
}
foreach ($p in 'abi f', 'abj s', 'abk f') {
    $n, $l = $p -split ' '; Mettre "${n}1"; Mettre "${n}2"; Attendre $true { @(Nouvelles).Count } | Out-Null; $d = @(Nouvelles)[0]; Start-Sleep 2; $repare = $false
    Note "   racine : $(Lister $d), Fusion : $(Lister "$d\Fusion")"
    if ($n -ne 'abj') { Voir "$n annonce abime" { Attendre $true { [Cle]::Sale($d) -eq '1' } } }     # celui-la : rien de visible avant le controle
    Note "   mot de passe : $(Ouvre)"
    Voir "$n, anomalies vues" { @(Controler "$d /C")[-1] } 3
    Voir "$n, anomalies corrigees" { @(Controler "$d /F")[-1] } 1; $repare = $true
    Voir "$n, contenu rendu" { Attendre $true { (Lister $d) -is [int] } }
    Note "   mot de passe : $(Ouvre)"; Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Note "   avec le volume chiffre ouvert : $script:code"
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$n sans anomalie" { $script:code } 0
    Voir "$n plus annonce abime" { [Cle]::Sale($d) } '0'
    Exact Fusion "$l.txt"
    Oter "${n}2"; Oter "${n}1"
}

Note '== retour'
foreach ($n in 'fus1', 'fus2') { Mettre $n; Start-Sleep 2; Voir "copie finale de $n" { Copie $n "$n.apres" } 'fait'; Oter $n }      # jamais les deux ensemble : rien n'est monte
python C:\essai\delta.py C:\essai | ForEach-Object { [Console]::WriteLine($_) }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

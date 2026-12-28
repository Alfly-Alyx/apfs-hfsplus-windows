# Essai du driver sur des volumes APFS chiffres : verrouilles, deverrouilles, ecrits, repares. Le kit contient alors chiffres.tgz (chiffres.sh).
# Le deverrouillage est fait par la demande du driver (driver/demandes.h) : aucun outil n'en est installe.
param([string]$Kit)
. "$Kit\commun.ps1"
function Brancher {
    Disque chiffres 'attach vdisk', 'rescan', 'select partition 1', 'assign letter=P noerr', 'select partition 2', 'assign letter=R noerr', 'select partition 3', 'assign letter=S noerr' | Out-Null
    Disque gros 'attach vdisk', 'rescan', 'select partition 1', 'assign letter=Q noerr' | Out-Null
    Start-Sleep 1
}
function Debrancher { Disque chiffres 'detach vdisk' | Out-Null; Disque gros 'detach vdisk' | Out-Null }
$mdp = "Essai 42 $([char]0xE9)"
$mots = @{ 'P:' = 'apfs-TEST'; 'Q:' = $mdp; 'R:' = $mdp; 'S:' = 'mdp' }

tar -xf "$Kit\chiffres.tgz" -C C:\essai
$sommes = @{}; Get-Content C:\essai\sommes.txt | ForEach-Object { $a, $b = $_ -split ' '; $sommes["${a}:"] = $b }
$compte = @{}; foreach ($i in 'p', 'q', 'r', 's') { $compte[$i] = @(Get-Content "C:\essai\$i.txt" -Encoding UTF8).Count }
. Installer
Brancher

Note '== verrouilles'
$t0 = Get-Date
foreach ($x in @(('P:', 'SingleVolume'), ('Q:', 'Chiffre'), ('S:', 'Essai'))) {
    $d, $nom = $x
    Note "   $d : $([Cle]::Infos("$d\"))"
    Voir "$d nomme malgre le verrou" { [Cle]::Infos("$d\") -replace ' lecture seule', '' } "APFS $nom"
    Voir "$d taille connue" { $i = [IO.DriveInfo]::new($d); $i.IsReady -and $i.TotalSize -gt 1000000 }
    Voir "$d contenu refuse, pas vide" { Lister $d } 'erreur 6002'
    Voir "$d creation refusee" { (Creer "$d\x.txt") -match '^refuse' }
    Note "   creation : $(Creer "$d\x.txt")"
    Voir "$d pas annonce abime" { [Cle]::Sale($d) } '0'
    Voir "$d mauvais mot de passe" { [Cle]::Ouvrir("\\.\$d", 'pas celui-la') } 'erreur 86'
    Voir "$d mot de passe vide" { [Cle]::Ouvrir("\\.\$d", '') } 'erreur 86'
    Voir "$d aucune cle rendue" { [Cle]::Cles($d) } 'fait 0'
    Voir "$d TRIM refuse" { [Cle]::Trim($d) -match '^erreur' }
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d verification refusee" { $script:code } 3
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "$d reparation refusee" { $script:code } 3
}
Voir 'demandes mal formees refusees' { (@(), @(1), [byte[]]::new(16), [byte[]](1, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 0, 0, 0, 0), [byte[]](2, 0, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7), [byte[]](1, 0, 0, 0, 9, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 65) | ForEach-Object { [Cle]::Brut('\\.\Q:', [byte[]]$_) }) -join ',' } (@('erreur 87') * 6 -join ',')
Voir 'R: volume en clair utilisable' { "$(Lister 'R:') $([Cle]::Liste('R:', 'C:\essai\r.txt', './Clair/') -replace '^[1-9]\d* ', 'lus ')" } '2 lus 0'
Voir 'R: volume voisin verrouille' { Lister 'R:\Secret' } 'erreur 6002'
Voir 'aucun evenement 55' { Evenements $t0 } 0
foreach ($d in 'P:', 'Q:', 'S:') { Voir "$d pas un octet change" { [Cle]::Disque($d, '') } $sommes[$d] }
[IO.File]::WriteAllText('R:\Clair\neuf.txt', 'ecrit a cote du verrou')
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'optimisation automatique avec des volumes verrouilles' { $script:code } 0
Lancer "$Kit\apfshfs-disk.exe" 'R: /D'; Voir 'R: defragmentation du volume en clair' { $script:code } 0
Lancer "$Kit\apfshfs-disk.exe" 'R: /F'; Voir 'R: verification a cote du verrou' { $script:code } 0

Note '== deverrouilles'
# Sans droits d'administrateur, par la racine.
@"
Add-Type -TypeDefinition ([IO.File]::ReadAllText('C:\essai\cle.cs'))
`$a = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')
"admin=`$a cles=`$([Cle]::Cles('Q:')) faux=`$([Cle]::Ouvrir('Q:\', 'non')) bon=`$([Cle]::Ouvrir('Q:\', "Essai 42 `$([char]0xE9)"))" | Set-Content C:\essai\simple.txt
"@ | Set-Content C:\essai\simple.ps1 -Encoding UTF8
$src = Get-Content "$Kit\commun.ps1" -Raw; $i = $src.IndexOf("Add-Type @'") + 11; [IO.File]::WriteAllText('C:\essai\cle.cs', $src.Substring($i, $src.IndexOf("`n'@", $i) - $i))
icacls C:\essai /grant 'Everyone:(OI)(CI)F' | Out-Null
runas /trustlevel:0x20000 'powershell -NoProfile -ExecutionPolicy Bypass -File C:\essai\simple.ps1' | Out-Null
for ($i = 0; $i -lt 60 -and -not (Test-Path C:\essai\simple.txt); $i++) { Start-Sleep -Milliseconds 500 }
Start-Sleep 1; Note "   $(Get-Content C:\essai\simple.txt -ErrorAction SilentlyContinue)"
Voir 'Q: deverrouille sans etre administrateur' { (Get-Content C:\essai\simple.txt) -match '^admin=False .*faux=erreur 86 bon=fait$' }
if ((Lister 'Q:') -match 'erreur') { Voir 'Q: deverrouille par le volume' { [Cle]::Ouvrir('\\.\Q:', $mdp) } 'fait' }
foreach ($d in 'P:', 'R:', 'S:') { Voir "$d deverrouille" { [Cle]::Ouvrir("\\.\$d", $mots[$d]) } 'fait' }
Voir 'deja deverrouille' { [Cle]::Ouvrir('\\.\P:', 'apfs-TEST') } 'erreur 87'
foreach ($i in 'p', 'q', 'r') { Voir "$($i): contenu exact" { [Cle]::Liste("${i}:", "C:\essai\$i.txt", './') } "$($compte[$i]) 0" }
Voir 'P: fichier fait par un Mac' { (Get-Content P:\passwords.txt -Raw).Length -gt 50 }
Voir 'P: plus en lecture seule' { [Cle]::Infos('P:\') } 'APFS SingleVolume'
Voir 'Q: cles rendues' { [Cle]::Cles('Q:') } 'fait 1'

Note '== ecriture'
$garde = @{}
foreach ($r in 'P:\essai', 'Q:\essai', 'R:\Secret\essai') {
    New-Item -ItemType Directory $r | Out-Null
    foreach ($n in 0, 1, 511, 4096, 4097, 70000, 300001) { $b = Octets $n ($n + 7); [IO.File]::WriteAllBytes("$r\f$n", $b); [IO.File]::WriteAllBytes('C:\essai\ref', $b); $garde["$r\f$n"] = Hache C:\essai\ref; Voir "$r\f$n relu" { Hache "$r\f$n" } $garde["$r\f$n"] }
    Voir "$r sans cache" { "$([Cle]::Direct("$r\direct1", 262144, 65536)) $([Cle]::Direct("$r\direct2", 65536, 4096)) $([Cle]::Direct("$r\direct3", 40960, 512))" } 'fait fait fait'
    $garde["$r\direct1"] = Hache "$r\direct1"
    $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile("$r\projection", 'Create', [NullString]::Value, 200000)
    $a = $m.CreateViewAccessor(); for ($j = 0; $j -lt 200000; $j += 1000) { $a.Write($j, [byte]($j / 1000 % 250 + 1)) }; $a.Flush(); $a.Dispose(); $m.Dispose()
    Voir "$r projection" { $b = [IO.File]::ReadAllBytes("$r\projection"); $x = 0; for ($j = 0; $j -lt 200000; $j += 1000) { if ($b[$j] -eq ($j / 1000 % 250 + 1)) { $x++ } }; "$($b.Length) $x" } '200000 200'
    $garde["$r\projection"] = Hache "$r\projection"
    $s = [IO.File]::Open("$r\f70000", 'Open', 'ReadWrite'); $s.Position = 33333; $s.Write((Octets 5000 9), 0, 5000); $s.SetLength(90000); $s.Close(); $b = Octets 70000 70007; (Octets 5000 9).CopyTo($b, 33333)
    Voir "$r modifie au milieu, allonge" { $x = [IO.File]::ReadAllBytes("$r\f70000"); $y = [byte[]]::new(90000); $b.CopyTo($y, 0); [Linq.Enumerable]::SequenceEqual($x, $y) }
    $garde["$r\f70000"] = Hache "$r\f70000"
    [IO.File]::WriteAllText("$r\marque.txt", ('MARQUE-EN-CLAIR-' * 20000)); $garde["$r\marque.txt"] = Hache "$r\marque.txt"
    cmd /c "mklink $r\lien f4097" | Out-Null; New-Item -ItemType HardLink "$r\dur" -Value "$r\f4097" | Out-Null
    Voir "$r liens" { "$((Hache "$r\lien") -eq $garde["$r\f4097"]) $((Hache "$r\dur") -eq $garde["$r\f4097"])" } 'True True'
    Rename-Item "$r\f511" 'renomme'; $garde["$r\renomme"] = $garde["$r\f511"]; $garde.Remove("$r\f511"); Remove-Item "$r\f4096"; $garde.Remove("$r\f4096")
    for ($i = 0; $i -lt $(if ($r[0] -eq 'P') { 6 } else { 30 }); $i++) { foreach ($m in 'm1', 'm2') { $x = [IO.File]::Open("$r\$m", 'Append'); $x.Write((Octets 20000 $i), 0, 20000); $x.Close() } }
    $garde["$r\m1"] = Hache "$r\m1"; $garde["$r\m2"] = Hache "$r\m2"
}
# Beaucoup de fichiers a la fois.
robocopy C:\Windows\System32\drivers Q:\copie *.sys /S /MT:8 /R:0 /W:0 /NP /NFL /NDL /NJH | Out-Null
Voir 'Q: copie a huit fils' { $a = Get-ChildItem C:\Windows\System32\drivers -Filter *.sys -File; $n = 0; foreach ($f in $a) { if ((Hache $f.FullName) -ne (Hache "Q:\copie\$($f.Name)")) { $n++ } }; "$($a.Count -gt 200) $n" } 'True 0'
foreach ($d in 'P:', 'Q:', 'R:') { Write-VolumeCache $d[0] -ErrorAction SilentlyContinue }
Start-Sleep 5
foreach ($d in 'P:', 'Q:', 'R:') { Voir "$d rien en clair sur le disque" { [Cle]::Disque($d, 'MARQUE-EN-CLAIR-MARQUE') } '0' }
[IO.File]::WriteAllText('R:\Clair\marque.txt', ('MARQUE-EN-CLAIR-' * 4)); Write-VolumeCache R -ErrorAction SilentlyContinue; Start-Sleep 5
Voir 'la recherche sait trouver' { [int][Cle]::Disque('R:', 'MARQUE-EN-CLAIR-MARQUE') -ge 1 }

Note '== defragmentation, TRIM, verification'
foreach ($d in 'P:', 'Q:', 'R:') {
    Lancer "$Kit\apfshfs-disk.exe" "$d /D"; Voir "$d defragmente" { $script:code -eq 0 -and $script:sortie -match '[1-9]\d* (rassembles|gathered)' }
    Voir "$d TRIM" { [Cle]::Trim($d) } 'fait True'
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d verification" { $script:code } 0
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "$d reparation, rien a faire" { $script:code } 0
    Voir "$d encore deverrouille" { [Cle]::Cles($d) } 'fait 1'
}
$faux = 0; foreach ($f in $garde.Keys) { if ((Hache $f) -ne $garde[$f]) { $faux++; Note "   change : $f" } }; Voir 'contenus gardes' { $faux } 0
foreach ($i in 'p', 'q', 'r') { Voir "$($i): anciens fichiers gardes" { [Cle]::Liste("${i}:", "C:\essai\$i.txt", './') } "$($compte[$i]) 0" }

Note '== volume chiffre abime'
Voir 'S: parcouru puis annonce abime' { cmd /c 'dir /s S:\ >nul 2>&1'; [Cle]::Sale('S:') } '1'
Voir 'S: evenement 55' { (Evenements $t0) -ge 1 }
Lancer "$Kit\apfshfs-disk.exe" 'S: /C'; Voir 'S: anomalies vues' { $script:code } 3
Lancer "$Kit\apfshfs-disk.exe" 'S: /F'; Voir 'S: repare' { $script:code } 1
Voir 'S: encore deverrouille' { [Cle]::Cles('S:') } 'fait 1'
Voir 'S: contenu repare' { [Cle]::Liste('S:', 'C:\essai\s.txt', './') } "$($compte['s']) 0"
Voir 'S: plus annonce abime' { [Cle]::Sale('S:') } '0'
Lancer "$Kit\apfshfs-disk.exe" 'S: /C'; Voir 'S: verification' { $script:code } 0

Note '== debranchement puis rebranchement'
[IO.File]::WriteAllText('Q:\essai\dernier.txt', 'juste avant'); Debrancher; Brancher
foreach ($d in 'P:', 'Q:', 'S:') { Voir "$d de nouveau verrouille" { Lister $d } 'erreur 6002' }
foreach ($d in 'P:', 'Q:', 'R:', 'S:') { Voir "$d deverrouille" { [Cle]::Ouvrir("\\.\$d", $mots[$d]) } 'fait' }
$faux = 0; foreach ($f in $garde.Keys) { if ((Hache $f) -ne $garde[$f]) { $faux++; Note "   change : $f" } }; Voir 'contenus retrouves' { $faux } 0
Voir 'dernier fichier' { Get-Content Q:\essai\dernier.txt -Raw } 'juste avant'
foreach ($i in 'p', 'q', 'r', 's') { Voir "$($i): anciens fichiers retrouves" { [Cle]::Liste("${i}:", "C:\essai\$i.txt", './') } "$($compte[$i]) 0" }
foreach ($d in 'Q:', 'R:') { Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d verification finale" { $script:code } 0 }
Debrancher
tar -C C:\essai -czf C:\essai\retour.tgz chiffres.vhdx
$t = [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\essai\retour.tgz')); Note "disque compresse : $($t.Length) caracteres"
if ($env:GITHUB_ACTIONS -eq 'true' -and $t.Length -lt 60000000) { '<<<DISQUE'; for ($i = 0; $i -lt $t.Length; $i += 4000) { $t.Substring($i, [Math]::Min(4000, $t.Length - $i)) }; 'DISQUE>>>' }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

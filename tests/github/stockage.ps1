# Essai du driver sur des volumes HFS+ ranges dans CoreStorage, l'ancien chiffrement de macOS : verrouilles, deverrouilles, ecrits, repares.
# Le kit contient alors stockage.tgz (stockage.sh). P: vient d'un Mac, les autres de tests/stockage.c.
param([string]$Kit)
. "$Kit\commun.ps1"
$lettres = 'P', 'Q', 'S', 'T', 'V', 'U'         # dans l'ordre des partitions ; T: disque de demarrage, V: Fusion Drive, U: en clair
function Racines { @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 2) }) }
# Le driver demande une lettre pour chaque partition CoreStorage ; la premiere fois, on la change pour celle de $lettres.
function Brancher {
    $avant = Racines; Disque stockage 'attach vdisk', 'rescan' | Out-Null
    for ($i = 0; $i -lt 20; $i++) { Start-Sleep 1; $l = @(Racines | Where-Object { $_ -notin $avant }); if ($l.Count -ge 6) { break } }
    if (-not $script:lues) { $script:lues = $l; Note "   lettres donnees : $l" }
    if ($l -contains 'P:' -and $l -contains 'V:') { return }
    $l = @($l | Sort-Object { [Cle]::Debut($_) })
    for ($i = 0; $i -lt $l.Count -and $i -lt 6; $i++) { $v = (mountvol $l[$i] /L).Trim(); mountvol $l[$i] /D; mountvol "$($lettres[$i]):" $v }
}
function Debrancher { Disque stockage 'detach vdisk' | Out-Null }
$mots = @{ 'P:' = 'fvde-TEST'; 'Q:' = "Essai 42 $([char]0xE9)"; 'S:' = 'mdp' }
$noms = @{ 'P:' = 'TestLV'; 'Q:' = "Coffre & $([char]0xE9)t$([char]0xE9)"; 'S:' = "Coffre & $([char]0xE9)t$([char]0xE9)" }
tar -xf "$Kit\stockage.tgz" -C C:\essai
$sommes = @{}; Get-Content C:\essai\sommes.txt | ForEach-Object { $a, $b = $_ -split ' '; $sommes[$a] = $b }
$compte = @{}; foreach ($i in 'p', 'q', 's', 'u') { $compte[$i] = @(Get-Content "C:\essai\$i.txt" -Encoding UTF8).Count }
. Installer
Brancher

Voir 'une lettre par partition CoreStorage' { $script:lues.Count } 6
Note '== verrouilles'
$t0 = Get-Date
foreach ($d in 'P:', 'Q:', 'S:') {
    Voir "$d nomme malgre le verrou" { [Cle]::Infos("$d\") -replace ' lecture seule', '' } "HFS+ $($noms[$d])"
    Voir "$d taille connue" { $i = [IO.DriveInfo]::new($d); $i.IsReady -and $i.TotalSize -gt 1000000 }
    Voir "$d contenu refuse, pas vide" { Lister $d } 'erreur 6002'
    Voir "$d creation refusee" { (Creer "$d\x.txt") -match '^refuse' }
    Voir "$d pas annonce abime" { [Cle]::Sale($d) } '0'
    Voir "$d mauvais mot de passe" { [Cle]::Ouvrir("\\.\$d", 'pas celui-la') } 'erreur 86'
    Voir "$d aucune cle rendue" { [Cle]::Cles($d) } 'fait 0'
    Voir "$d TRIM refuse" { [Cle]::Trim($d) -match '^erreur' }
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d verification refusee" { $script:code } 3
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "$d reparation refusee" { $script:code } 3
}
foreach ($d in 'T:', 'V:') {                    # rien ne les ouvre : une erreur claire, et rien d'ecrit
    Voir "$d reconnu" { [Cle]::Infos("$d\") -match '^HFS\+' }
    Voir "$d contenu refuse, pas vide" { Lister $d } 'erreur 50'
    Voir "$d mot de passe sans effet" { [Cle]::Ouvrir("\\.\$d", 'mdp') } 'erreur 50'
    Voir "$d creation refusee" { (Creer "$d\x.txt") -match '^refuse' }
    Voir "$d pas annonce abime" { [Cle]::Sale($d) } '0'
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "$d reparation refusee" { $script:code } 3
}
Voir 'U: en clair, lu sans rien demander' { [Cle]::Liste('U:', 'C:\essai\u.txt', './') } "$($compte['u']) 0"
Voir 'U: aucun mot de passe attendu' { [Cle]::Ouvrir('\\.\U:', 'mdp') } 'erreur 87'
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'optimisation automatique avec des volumes verrouilles' { $script:code } 0
Voir 'aucun evenement 55' { Evenements $t0 } 0
foreach ($x in @(('P:', 'p'), ('Q:', 'q'), ('S:', 's'), ('T:', 't1'), ('V:', 't2'))) { $d, $i = $x; Voir "$d pas un octet change" { [Cle]::Disque($d, '') } $sommes[$i] }

Note '== deverrouilles'
foreach ($d in 'P:', 'Q:', 'S:') { Voir "$d deverrouille par sa racine" { [Cle]::Ouvrir("$d\", $mots[$d]) } 'fait' }
Voir 'deja deverrouille' { [Cle]::Ouvrir('\\.\P:', 'fvde-TEST') } 'erreur 87'
foreach ($i in 'p', 'q') { Voir "$($i): contenu exact" { [Cle]::Liste("${i}:", "C:\essai\$i.txt", './') } "$($compte[$i]) 0"; Voir "$($i): cles rendues" { [Cle]::Cles("${i}:") } 'fait 1' }
Voir 'P: plus en lecture seule' { [Cle]::Infos('P:\') } 'HFS+ TestLV'

Note '== ecriture'
$garde = @{}
foreach ($r in 'P:\essai', 'Q:\essai', 'U:\essai') {
    New-Item -ItemType Directory $r | Out-Null
    foreach ($n in 0, 1, 511, 4096, 4097, 70000, 300001) { $b = Octets $n ($n + 7); [IO.File]::WriteAllBytes("$r\f$n", $b); [IO.File]::WriteAllBytes('C:\essai\ref', $b); $garde["$r\f$n"] = Hache C:\essai\ref; Voir "$r\f$n relu" { Hache "$r\f$n" } $garde["$r\f$n"] }
    Voir "$r sans cache" { "$([Cle]::Direct("$r\direct1", 262144, 65536)) $([Cle]::Direct("$r\direct2", 65536, 4096)) $([Cle]::Direct("$r\direct3", 40960, 512))" } 'fait fait fait'
    $garde["$r\direct1"] = Hache "$r\direct1"
    $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile("$r\projection", 'Create', [NullString]::Value, 200000)
    $a = $m.CreateViewAccessor(); for ($j = 0; $j -lt 200000; $j += 1000) { $a.Write($j, [byte]($j / 1000 % 250 + 1)) }; $a.Flush(); $a.Dispose(); $m.Dispose()
    Voir "$r projection" { $b = [IO.File]::ReadAllBytes("$r\projection"); $x = 0; for ($j = 0; $j -lt 200000; $j += 1000) { if ($b[$j] -eq ($j / 1000 % 250 + 1)) { $x++ } }; "$($b.Length) $x" } '200000 200'
    $s = [IO.File]::Open("$r\f70000", 'Open', 'ReadWrite'); $s.Position = 33333; $s.Write((Octets 5000 9), 0, 5000); $s.SetLength(90000); $s.Close(); $b = Octets 70000 70007; (Octets 5000 9).CopyTo($b, 33333)
    Voir "$r modifie au milieu, allonge" { $x = [IO.File]::ReadAllBytes("$r\f70000"); $y = [byte[]]::new(90000); $b.CopyTo($y, 0); [Linq.Enumerable]::SequenceEqual($x, $y) }
    [IO.File]::WriteAllText("$r\marque.txt", ('MARQUE-EN-CLAIR-' * 20000))
    foreach ($f in 'projection', 'f70000', 'marque.txt') { $garde["$r\$f"] = Hache "$r\$f" }
    cmd /c "mklink $r\lien f4097" | Out-Null; New-Item -ItemType HardLink "$r\dur" -Value "$r\f4097" | Out-Null
    Voir "$r liens" { "$((Hache "$r\lien") -eq $garde["$r\f4097"]) $((Hache "$r\dur") -eq $garde["$r\f4097"])" } 'True True'
    Rename-Item "$r\f511" 'renomme'; $garde["$r\renomme"] = $garde["$r\f511"]; $garde.Remove("$r\f511"); Remove-Item "$r\f4096"; $garde.Remove("$r\f4096")
    for ($i = 0; $i -lt 20; $i++) { foreach ($m in 'm1', 'm2') { $x = [IO.File]::Open("$r\$m", 'Append'); $x.Write((Octets 20000 $i), 0, 20000); $x.Close() } }
    $garde["$r\m1"] = Hache "$r\m1"; $garde["$r\m2"] = Hache "$r\m2"
}
robocopy C:\Windows\System32\drivers Q:\copie *.sys /MT:8 /R:0 /W:0 /NP /NFL /NDL /NJH | Out-Null
Voir 'Q: copie a huit fils, sur 23 morceaux' { $a = Get-ChildItem C:\Windows\System32\drivers -Filter *.sys -File; $n = 0; foreach ($f in $a) { if ((Hache $f.FullName) -ne (Hache "Q:\copie\$($f.Name)")) { $n++ } }; "$($a.Count -gt 200) $n" } 'True 0'
foreach ($d in 'P', 'Q', 'U') { Write-VolumeCache $d -ErrorAction SilentlyContinue }; Start-Sleep 5
foreach ($d in 'P:', 'Q:') { Voir "$d rien en clair sur le disque" { [Cle]::Disque($d, 'MARQUE-EN-CLAIR-MARQUE') } '0' }
Voir 'la recherche sait trouver' { [int][Cle]::Disque('U:', 'MARQUE-EN-CLAIR-MARQUE') -ge 1 }

Note '== defragmentation, TRIM, verification'
foreach ($d in 'P:', 'Q:', 'U:') {
    Lancer "$Kit\apfshfs-disk.exe" "$d /D"; Voir "$d defragmente" { $script:code -eq 0 -and $script:sortie -match '[1-9]\d* (rassembles|gathered)' }
    Voir "$d TRIM" { [Cle]::Trim($d) } 'fait True'
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d verification" { $script:code } 0
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "$d reparation, rien a faire" { $script:code } 0
}
foreach ($d in 'P:', 'Q:') { Voir "$d encore deverrouille" { [Cle]::Cles($d) } 'fait 1' }
$faux = 0; foreach ($f in $garde.Keys) { if ((Hache $f) -ne $garde[$f]) { $faux++; Note "   change : $f" } }; Voir 'contenus gardes' { $faux } 0
foreach ($i in 'p', 'q', 'u') { Voir "$($i): anciens fichiers gardes" { [Cle]::Liste("${i}:", "C:\essai\$i.txt", './') } "$($compte[$i]) 0" }

Note '== volume abime'
cmd /c 'dir /s S:\ >nul 2>&1'; Voir 'S: annonce abime' { [Cle]::Sale('S:') } '1'
Voir 'S: evenement 55' { (Evenements $t0) -ge 1 }
Lancer "$Kit\apfshfs-disk.exe" 'S: /F'; Voir 'S: repare' { $script:code } 1
Voir 'S: encore deverrouille' { [Cle]::Cles('S:') } 'fait 1'
Voir 'S: contenu repare' { [Cle]::Liste('S:', 'C:\essai\s.txt', './') } "$($compte['s']) 0"
Voir 'S: plus annonce abime' { [Cle]::Sale('S:') } '0'
Lancer "$Kit\apfshfs-disk.exe" 'S: /C'; Voir 'S: verification' { $script:code } 0

Note '== debranchement puis rebranchement'
[IO.File]::WriteAllText('Q:\essai\dernier.txt', 'juste avant'); Debrancher; Brancher
foreach ($d in 'P:', 'Q:', 'S:') { Voir "$d de nouveau verrouille" { Lister $d } 'erreur 6002' }
foreach ($d in 'P:', 'Q:', 'S:') { Voir "$d deverrouille" { [Cle]::Ouvrir("\\.\$d", $mots[$d]) } 'fait' }
$faux = 0; foreach ($f in $garde.Keys) { if ((Hache $f) -ne $garde[$f]) { $faux++; Note "   change : $f" } }; Voir 'contenus retrouves' { $faux } 0
Voir 'dernier fichier' { Get-Content Q:\essai\dernier.txt -Raw } 'juste avant'
foreach ($i in 'p', 'q', 's', 'u') { Voir "$($i): anciens fichiers retrouves" { [Cle]::Liste("${i}:", "C:\essai\$i.txt", './') } "$($compte[$i]) 0"; Lancer "$Kit\apfshfs-disk.exe" "${i}: /C"; Voir "$($i): verification finale" { $script:code } 0 }
Debrancher
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

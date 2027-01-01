# Essai du driver sur un volume HFS+ chiffre (CoreStorage) de 2,5 To : ecriture au-dela de 1 To, coupures, verification.
# Le kit contient alors gros.tgz.aa, .ab... : gros.vhdx (conteneur d'un vrai Mac, agrandi, mot de passe fvde-TEST) et g.txt (empreintes).
param([string]$Kit)
. "$Kit\commun.ps1"
function Racines { @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 2) }) }
cmd /c "copy /b `"$Kit\gros.tgz.*`" C:\essai\gros.tgz" | Out-Null; tar -xf C:\essai\gros.tgz -C C:\essai; $avant = Racines
$compte = @(Get-Content C:\essai\g.txt -Encoding UTF8).Count
. Poser
function Brancher {
    Disque gros 'attach vdisk' | Out-Null
    for ($i = 0; $i -lt 60; $i++) { $l = @(Racines | Where-Object { $_ -notin $avant }); if ($l.Count) { break }; Start-Sleep -Milliseconds 500 }
    $script:d = $l[0]
}
$t0 = Get-Date; Brancher
Voir 'verrouille' { Lister $d } 'erreur 6002'
Voir 'taille' { [int]([IO.DriveInfo]::new($d).TotalSize / 1GB) } 2560
Voir 'deverrouille' { [Cle]::Ouvrir("\\.\$d", 'fvde-TEST') } 'fait'
Voir 'pas en lecture seule' { [Cle]::Infos("$d\") -notmatch 'lecture seule' }
Voir 'anciens fichiers' { [Cle]::Liste($d, 'C:\essai\g.txt', './') } "$compte 0"
$garde = @{}
New-Item -ItemType Directory "$d\essai" | Out-Null
foreach ($n in 0, 1, 511, 4097, 70000, 3000001) { $b = Octets $n ($n + 7); [IO.File]::WriteAllBytes("$d\essai\f$n", $b); [IO.File]::WriteAllBytes('C:\essai\ref', $b); $garde["essai\f$n"] = Hache C:\essai\ref; Voir "f$n relu" { Hache "$d\essai\f$n" } $garde["essai\f$n"] }
Voir 'sans cache' { "$([Cle]::Direct("$d\essai\direct1", 262144, 65536)) $([Cle]::Direct("$d\essai\direct3", 40960, 512))" } 'fait fait'
foreach ($f in 'direct1', 'direct3') { $garde["essai\$f"] = Hache "$d\essai\$f" }
robocopy C:\Windows\System32\drivers "$d\copie" *.sys /MT:8 /R:0 /W:0 /NP /NFL /NDL /NJH | Out-Null
Voir 'copie a huit fils' { $a = Get-ChildItem C:\Windows\System32\drivers -Filter *.sys -File; $n = 0; foreach ($f in $a) { if ((Hache $f.FullName) -ne (Hache "$d\copie\$($f.Name)")) { $n++ } }; "$($a.Count -gt 200) $n" } 'True 0'
# Un fichier de l'image occupe deja tout le debut : ce qui est ecrit ici tombe au-dela de 1 To.
Voir 'plus de 1 To occupe' { $i = [IO.DriveInfo]::new($d); ($i.TotalSize - $i.TotalFreeSpace) -gt 1TB }
Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir 'verification' { $script:code } 0

# Un disque virtuel extensible grandit a 16 Mo/s avec nos ecritures : la duree depend surtout de ce que le programme a deja mis en memoire.
Note '== arrachages pendant l''ecriture'
for ($k = 0; $k -lt 5; $k++) {
    [IO.File]::WriteAllBytes("$d\essai\sur$k", (Octets 500000 (90 + $k))); $s = [IO.File]::Open("$d\essai\sur$k", 'Open', 'ReadWrite'); $s.Flush($true); $s.Close()
    [IO.File]::WriteAllBytes('C:\essai\ref', (Octets 500000 (90 + $k))); $garde["essai\sur$k"] = Hache C:\essai\ref
    $j = Start-Job { param($d, $k) New-Item -ItemType Directory "$d\vrac$k"; $r = New-Object Random $k; for ($i = 0; ; $i++) { $b = [byte[]]::new($r.Next(200000)); [IO.File]::WriteAllBytes("$d\vrac$k\$i", $b); if ($i % 3 -eq 2) { [IO.File]::Delete("$d\vrac$k\$($i - 1)") } } } -ArgumentList $d, $k
    Start-Sleep -Milliseconds (2500 + 900 * $k); $m = [Diagnostics.Stopwatch]::StartNew(); Disque gros 'detach vdisk' | Out-Null; $s = [int]$m.Elapsed.TotalSeconds; Voir "arrachage $k : retrait en $s s, moins de 120" { $s -lt 120 }; Stop-Job $j; Remove-Job $j -Force; Start-Sleep 1
    Brancher; Voir "arrachage $k : deverrouille" { [Cle]::Ouvrir("\\.\$d", 'fvde-TEST') } 'fait'
    $faux = 0; foreach ($f in $garde.Keys) { if ((Hache "$d\$f") -ne $garde[$f]) { $faux++; Note "   change : $f" } }; Voir "arrachage $k : fichiers valides gardes" { $faux } 0
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "arrachage $k : volume sain" { $script:code } 0
}
Voir 'anciens fichiers gardes' { [Cle]::Liste($d, 'C:\essai\g.txt', './') } "$compte 0"
Voir 'aucun evenement 55' { Evenements $t0 } 0
Disque gros 'detach vdisk' | Out-Null
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

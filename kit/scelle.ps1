# Essai du driver sur des volumes APFS scelles, comme celui du systeme de macOS (tests/sceller.c) : lecture seule.
# Le kit contient alors scelle.tgz : scelle.vhdx (scelle, montre par un instantane, au sceau brise), s1.txt a s3.txt, sommes.txt.
param([string]$Kit)
. "$Kit\commun.ps1"
function Racines { @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 2) }) }
tar -xf "$Kit\scelle.tgz" -C C:\essai; $avant = Racines
$sommes = @{}; Get-Content C:\essai\sommes.txt | ForEach-Object { $a, $b = $_ -split ' '; $sommes[$a] = $b }
. Poser
$t0 = Get-Date; Disque scelle 'attach vdisk' | Out-Null
for ($i = 0; $i -lt 60; $i++) { $l = @(Racines | Where-Object { $_ -notin $avant }); if ($l.Count -ge 3) { break }; Start-Sleep -Milliseconds 500 }
Voir 'une lettre par volume' { $l.Count } 3
$l = @($l | Sort-Object { [Cle]::Debut($_) }); $k = 0
foreach ($d in $l) {
    $k++; $n = @(Get-Content "C:\essai\s$k.txt").Count
    Voir "$d nom" { [Cle]::Infos("$d\") } 'APFS Scelle lecture seule'
    Voir "$d contenu exact" { [Cle]::Liste($d, "C:\essai\s$k.txt", './') } "$n 0"
    Voir "$d creation refusee" { Creer "$d\x.txt" } 'refuse 19'
    Voir "$d pas annonce abime" { [Cle]::Sale($d) } '0'
    foreach ($o in '/C', '/F') { Lancer "$Kit\apfshfs-disk.exe" "$d $o"; Voir "$d verification $o refusee" { $script:code } 3 }
    Voir "$d pas un octet change" { [Cle]::Disque($d, '') } $sommes["s$k"]
}
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'optimisation automatique' { $script:code } 0
Voir 'aucun evenement 55' { Evenements $t0 } 0
Disque scelle 'detach vdisk' | Out-Null
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

# Changer la lettre d'un volume, le reformater : sain, verrouille, illisible. Une partition qui porte un type d'Apple n'a pas de volume pour diskpart
# (cache ou OEM pour lui, sain ou non) : Set-Partition et format, eux, la traitent.
param([string]$Kit)
. "$Kit\commun.ps1"
foreach ($t in 'secours', 'deux', 'alertes', 'chiffres') { if (Test-Path "$Kit\$t.tgz") { tar -xf "$Kit\$t.tgz" -C C:\essai } }
. Poser
function Part($nom, $lignes) { ((Disque $nom $lignes) -split "`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -and $_ -notmatch 'DiskPart|Copyright|On computer' }) -join ' | ' }
foreach ($nom in 'deux', 'secours', 'alertes', 'chiffres') {
    if (-not (Test-Path "C:\essai\$nom.vhdx")) { continue }
    Note "== $nom"; Disque $nom 'attach vdisk' | Out-Null; Start-Sleep 4
    $n = (Get-DiskImage "C:\essai\$nom.vhdx").Number
    foreach ($p in @(Get-Partition -DiskNumber $n | Sort-Object Offset)) {
        $pomme = $p.GptType -match '^.(7c3457ef|48465300|53746f72)'; $l = "$($p.DriveLetter):"; $k = $p.PartitionNumber; $v = $p.AccessPaths | Where-Object { $_ -match '^\\\\\?\\Volume' } | Select-Object -First 1
        Note "-- partition $k, $l $([Cle]::Infos("$l\"))"
        Note "   Get-Volume : $((Get-Volume -Partition $p -ErrorAction SilentlyContinue | ForEach-Object { "$($_.DriveLetter) $($_.FileSystemType) '$($_.FileSystem)' $($_.HealthStatus) $($_.Size) $($_.SizeRemaining)" }) -join ' ; ')"
        Note "   $((fsutil.exe volume diskfree $l 2>&1 | Out-String) -replace '\s+', ' ')"
        Note "   $(Part $nom "select partition $k", 'detail partition')"
        Voir "$nom $k : vu par diskpart" { (Part $nom "select partition $k", 'detail partition') -match 'There is no volume' } $pomme
        $m = 'K', 'J', 'I', 'H', 'G', 'O', 'S', 'U', 'V', 'W' | Where-Object { -not (Test-Path "$($_):") -and [Cle]::Infos("$($_):\") -match 'erreur [23]$' } | Select-Object -First 1
        $r = Part $nom "select partition $k", "assign letter=$m"; Start-Sleep 1; Note "   $r"
        Voir "$nom $k : lettre changee par diskpart, si elle voit le volume" { [Cle]::Infos("$($m):\") -notmatch 'erreur [23]$' } (-not $pomme)
        $r = Part $nom 'rescan', "select partition $k", "remove letter=$m", "assign letter=$($l[0])"; Start-Sleep 1; Note "   $r"
        Voir "$nom $k : lettre rendue" { [Cle]::Infos("$l\") -notmatch 'erreur [23]$' }
        Voir "$nom $k : lettre changee par Set-Partition" { $x = Get-Partition -DiskNumber $n -PartitionNumber $k; Set-Partition -InputObject $x -NewDriveLetter $m -ErrorAction Stop; Start-Sleep 1; [Cle]::Infos("$($m):\") -notmatch 'erreur [23]$' }
    }
    Note "   $(Part $nom 'list volume')"
    foreach ($p in @(Get-Partition -DiskNumber $n | Sort-Object Offset | Select-Object -First 2)) {
        $k = $p.PartitionNumber; $l = "$($p.DriveLetter):"; $r = ('' | format.com $l /fs:NTFS /q /y /v:Neuf 2>&1 | Out-String) -replace '\s+', ' '; Note "   $r"
        Voir "$nom $k : reformate en NTFS par format" { [Cle]::Infos("$l\") } 'NTFS Neuf'; Voir "$nom $k : ecriture" { Creer "$l\x.txt" } 'ecrit'
    }
    # Une partition qui garde un type d'Apple ne recoit pas de lettre de Windows pour du NTFS : le type est a changer aussi (README).
    $basique = '{ebd0a0a2-b9e5-4433-87c0-68b6b72699c7}'
    foreach ($p in @(Get-Partition -DiskNumber $n | Sort-Object Offset | Select-Object -First 2)) { if ($p.GptType -and $p.GptType -ne $basique) { Note "   type $($p.GptType) change"; Set-Partition -InputObject $p -GptType $basique } }
    Disque $nom 'detach vdisk' | Out-Null; Start-Sleep 1; Disque $nom 'attach vdisk' | Out-Null; Start-Sleep 4
    foreach ($p in @(Get-Partition -DiskNumber $n | Sort-Object Offset | Select-Object -First 2)) { Voir "$nom $($p.PartitionNumber) : NTFS, avec une lettre, apres rebranchement" { [Cle]::Infos("$($p.DriveLetter):\") } 'NTFS Neuf' }
    Disque $nom 'detach vdisk' | Out-Null
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

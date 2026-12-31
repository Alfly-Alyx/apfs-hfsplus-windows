# Changer la lettre d'un volume, le reformater : sain, verrouille, illisible. Ce que diskpart et la gestion des disques en voient.
param([string]$Kit)
. "$Kit\commun.ps1"
foreach ($t in 'secours', 'deux', 'alertes', 'chiffres') { if (Test-Path "$Kit\$t.tgz") { tar -xf "$Kit\$t.tgz" -C C:\essai } }
. Installer
function Part($nom, $lignes) { ((Disque $nom $lignes) -split "`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -and $_ -notmatch 'DiskPart|Copyright|On computer' }) -join ' | ' }
foreach ($nom in 'deux', 'secours', 'alertes', 'chiffres') {
    if (-not (Test-Path "C:\essai\$nom.vhdx")) { continue }
    Note "== $nom"; Disque $nom 'attach vdisk' | Out-Null; Start-Sleep 4
    $n = (Get-DiskImage "C:\essai\$nom.vhdx").Number
    foreach ($p in @(Get-Partition -DiskNumber $n | Sort-Object Offset)) {
        $l = "$($p.DriveLetter):"; $k = $p.PartitionNumber; $v = $p.AccessPaths | Where-Object { $_ -match '^\\\\\?\\Volume' } | Select-Object -First 1
        Note "-- partition $k, $l $([Cle]::Infos("$l\"))"
        Note "   Get-Volume : $((Get-Volume -Partition $p -ErrorAction SilentlyContinue | ForEach-Object { "$($_.DriveLetter) $($_.FileSystemType) '$($_.FileSystem)' $($_.HealthStatus) $($_.Size) $($_.SizeRemaining)" }) -join ' ; ')"
        Note "   $((fsutil.exe volume diskfree $l 2>&1 | Out-String) -replace '\s+', ' ')"
        Note "   $(Part $nom "select partition $k", 'detail partition')"
        Voir "$nom $k : vu par diskpart" { (Part $nom "select partition $k", 'detail partition') -match 'There is no volume' } $false
        $m = 'K', 'J', 'I', 'H', 'G', 'O', 'S', 'U', 'V', 'W' | Where-Object { -not (Test-Path "$($_):") -and [Cle]::Infos("$($_):\") -match 'erreur [23]$' } | Select-Object -First 1
        $r = Part $nom "select partition $k", "assign letter=$m"; Start-Sleep 1; Note "   $r"
        Voir "$nom $k : lettre changee par diskpart" { [Cle]::Infos("$($m):\") -notmatch 'erreur [23]$' }
        $r = Part $nom 'rescan', "select partition $k", "remove letter=$m", "assign letter=$($l[0])"; Start-Sleep 1; Note "   $r"
        Voir "$nom $k : lettre rendue" { [Cle]::Infos("$l\") -notmatch 'erreur [23]$' }
        Voir "$nom $k : lettre changee par Set-Partition" { $x = Get-Partition -DiskNumber $n -PartitionNumber $k; Set-Partition -InputObject $x -NewDriveLetter $m -ErrorAction Stop; Start-Sleep 1; [Cle]::Infos("$($m):\") -notmatch 'erreur [23]$' }
    }
    Note "   $(Part $nom 'list volume')"
    foreach ($p in @(Get-Partition -DiskNumber $n | Sort-Object Offset | Select-Object -First 2)) {
        $k = $p.PartitionNumber; $r = Part $nom "select partition $k", 'format fs=ntfs quick'; Note "   $r"
        Voir "$nom $k : reformate en NTFS par diskpart" { (Get-Volume -Partition (Get-Partition -DiskNumber $n -PartitionNumber $k)).FileSystemType } 'NTFS'
    }
    Disque $nom 'detach vdisk' | Out-Null
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

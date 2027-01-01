# TRIM d'un petit volume sur un VHDX extensible : le fichier VHDX diminue-t-il, comme avec NTFS ? FATX : des tranches trop petites ne couvraient aucun
# bloc entier de 32 Mio du VHDX, et rien n'etait rendu.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("Add-Type @'") + 11; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $repere = @{}; $n = 0
foreach ($taille in 130, 260, 420) { foreach ($f in 'NTFS', 'APFS', 'HFS+ journaled', 'HFS') {
    $n++; $v = "C:\essai\t$n.vhdx"
    @("create vdisk file=$v maximum=$taille type=expandable", 'attach vdisk', 'create partition primary', 'assign letter=V') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
    if ($f -eq 'NTFS') { Format-Volume -DriveLetter V -FileSystem NTFS -Confirm:$false | Out-Null } else { Voir "$f, $taille Mo, formate" { [Fu]::Formater($dll, '\??\V:', $f) } 0 }
    $k = 0; try { while ($true) { [IO.File]::WriteAllBytes("V:\$k", (Octets 4000000 $k)); $k++ } } catch { }
    Write-VolumeCache V; $h = Hache 'V:\1'; $plein = (Get-Item $v).Length; for ($i = 0; $i -lt $k; $i++) { if ($i -ne 1) { [IO.File]::Delete("V:\$i") } }; Write-VolumeCache V; Start-Sleep 2
    if ($f -eq 'NTFS') { defrag V: /L | Out-Null } else { Lancer "$Kit\apfshfs-disk.exe" 'V: /L'; Voir "$f, $taille Mo, TRIM" { $script:code } 0 }
    Start-Sleep 3; $monte = (Get-Item $v).Length
    "select vdisk file=$v", 'detach vdisk' | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1; $vide = (Get-Item $v).Length
    "select vdisk file=$v", 'attach vdisk' | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; for ($i = 0; $i -lt 40 -and -not (Test-Path V:\1); $i++) { Start-Sleep -Milliseconds 250 }
    Note "   $f, $taille Mo : VHDX plein $($plein -shr 20), apres TRIM $($monte -shr 20), detache $($vide -shr 20) Mio"
    if ($f -eq 'NTFS') { $repere[$taille] = $plein - $vide } else {
        Voir "$f, $taille Mo : le fichier garde est intact" { Hache 'V:\1' } $h
        Voir "$f, $taille Mo : le VHDX rend autant que NTFS, a 64 Mio pres" { $plein - $vide -ge $repere[$taille] - 64MB -and ($repere[$taille] -lt 32MB -or $plein - $vide -ge 32MB) }
    }
    "select vdisk file=$v", 'detach vdisk' | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Remove-Item $v
} }
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

# Formater chez nous un volume NTFS que BitLocker est encore en train de chiffrer, le remplir, puis laisser BitLocker finir : il chiffre alors sous nous, et
# demande peut-etre la carte de nos blocs. Aucun fichier ne doit changer. Le chiffrement est mis en pause pour que le formatage tombe au milieu.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("`nAdd-Type @'") + 12; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   BitLocker : $($r.ExitCode)"
$m = "Zz9-$([guid]::NewGuid())"; $mot = ConvertTo-SecureString $m -AsPlainText -Force
function Etat { $v = Get-BitLockerVolume P: -ErrorAction SilentlyContinue; "$($v.VolumeStatus) $($v.EncryptionPercentage) %" }
function Faux { "$(@($script:h.Keys | Where-Object { try { (Hache $_) -ne $script:h[$_] } catch { $true } }).Count) sur $($script:h.Count)" }
function Ecrire($combien, $taille) { for ($i = 0; $i -lt $combien; $i++) { $script:g++; $x = "P:\d\$script:g"; try { [IO.File]::WriteAllBytes($x, (Octets $taille $script:g)); $script:h[$x] = Hache $x } catch { Remove-Item $x -ErrorAction SilentlyContinue; break } } }
foreach ($f in 'APFS', 'HFS+ journaled', 'HFS+', 'HFS') { foreach ($utile in $true, $false) {
    Note "== $f, espace utilise seulement : $utile"; $script:h = @{}; $script:g = 0; $fs = ($f -split ' ')[0]
    @('create vdisk file=C:\essai\e.vhdx maximum=1520 type=expandable', 'attach vdisk', 'create partition primary size=1500', 'assign letter=P') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Format-Volume -DriveLetter P -FileSystem NTFS -Confirm:$false | Out-Null
    1..45 | ForEach-Object { [IO.File]::WriteAllBytes("P:\avant$_", (Octets 20MB $_)) }; Write-VolumeCache P
    Enable-BitLocker P: -PasswordProtector -Password $mot -UsedSpaceOnly:$utile -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null
    $o = (manage-bde.exe -pause P: | Out-String) -replace '\s+', ' '; $e = Etat; Note "   pause : $e ; $o"
    Voir 'encore en train de chiffrer' { $e -match 'Paused|InProgress' }
    Voir "$f formate" { [Fu]::Formater($dll, '\??\P:', $f) } 0; New-Item -ItemType Directory P:\d | Out-Null
    Ecrire 30 20MB; Ecrire 300 70000; Write-VolumeCache P; Note "   $($script:h.Count) fichiers ecrits, $(Etat)"
    Voir 'en pause, fichiers faux' { Faux } "0 sur $($script:h.Count)"
    manage-bde.exe -resume P: | Out-Null; Ecrire 300 70000; Ecrire 100 20MB; Ecrire 3000 4096      # jusqu'au dernier bloc, pendant que BitLocker chiffre
    $p = ''; $fixe = 0; foreach ($i in 1..300) { $e = Etat; if ($e -like 'FullyEncrypted*') { break }; if ($e -eq $p) { if (++$fixe -ge 60) { break } } else { $fixe = 0; $p = $e }; Start-Sleep 1 }
    Note "   apres la reprise : $e, $($script:h.Count) fichiers, libre $((New-Object IO.DriveInfo P).AvailableFreeSpace)"; if ($e -notlike 'FullyEncrypted*') { Note "   BitLocker n'avance plus" }
    Voir 'repris, fichiers faux' { Faux } "0 sur $($script:h.Count)"
    Voir 'verrouille' { (Lock-BitLocker P: -ForceDismount).LockStatus } 'Locked'; Voir 'deverrouille' { (Unlock-BitLocker P: -Password $mot).LockStatus } 'Unlocked'; Start-Sleep 2; Voir 'deverrouille, fichiers faux' { Faux } "0 sur $($script:h.Count)"
    Disque 'e' 'detach vdisk' | Out-Null; Start-Sleep 1; Disque 'e' 'attach vdisk' | Out-Null; Start-Sleep 3; Unlock-BitLocker P: -Password $mot -ErrorAction SilentlyContinue | Out-Null; Start-Sleep 2
    Voir 'rebranche' { [Cle]::Infos('P:\') -like "$fs *" -and [Cle]::Infos('P:\') -notmatch 'lecture seule' }; Voir 'rebranche, fichiers faux' { Faux } "0 sur $($script:h.Count)"; Note "   $(Etat)"
    Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir 'volume sain' { $script:code } 0
    Disque 'e' 'detach vdisk' | Out-Null; Remove-Item C:\essai\e.vhdx -ErrorAction SilentlyContinue
} }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

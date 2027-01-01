# Disque arrache juste apres la fermeture des fichiers : que reste-t-il ? NTFS, FAT32, exFAT et nos formats, disque interne puis
# declare "Suppression rapide". Avec cette regle, tout ce qui etait ferme doit etre la.
param([string]$Kit, [string]$Mode = 'interne', [int]$Tours = 5)
. "$Kit\vitesse-commun.ps1"
# Detacher un disque virtuel, ou celui qui le porte, laisse Windows tout ecrire d'abord. Ici le contenu brut du disque est copie juste apres les
# fermetures, puis relu a part : seul compte ce qui y etait. NTFS en regle interne doit donc perdre des donnees.
$vhd = $ou -replace 'v\.vhdx$', 'r.vhd'; $image = "$vhd.brut"; $taille = 96MB
@("select vdisk file=$ou", 'detach vdisk', "create vdisk file=$vhd maximum=96 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V') | Set-Content C:\essai\p.txt -Encoding ascii
$sortie = diskpart /s C:\essai\p.txt; if (-not (Test-Path V:\)) { Note "ARRET disque absent : $($sortie -join ' ')"; exit 1 }
@("select vdisk file=$vhd", 'detach vdisk') | Set-Content C:\essai\l.txt -Encoding ascii
@("select vdisk file=$vhd", 'attach vdisk') | Set-Content C:\essai\a.txt -Encoding ascii
function Rattacher($Image) {
    if ($Image) { $null = diskpart /s C:\essai\l.txt; [V]::Remettre($Image, $vhd) }
    for ($q = 0; $q -lt 5 -and -not (Test-Path V:\); $q++) { $null = diskpart /s C:\essai\a.txt; for ($t = 0; $t -lt 20 -and -not (Test-Path V:\); $t++) { Start-Sleep -Milliseconds 250 } }
    (Get-Partition -DriveLetter V).DiskNumber
}
foreach ($regle in 'interne', 'usb') {
    foreach ($n in $tous) {
        $null = Formater $n; $bons = 0; $detail = @()
        for ($t = 0; $t -lt $Tours; $t++) {
            try {
                $k = Rattacher; $o = [V]::Declarer($k, $(if ($regle -eq 'usb') { 1 } else { 0 })); [V]::Froid('V:')       # la regle est lue au montage
                $r = [V]::Photo('V:', $k, $taille, $t, $image); $k = Rattacher $image; $v = [V]::Verifier('V:', $t); if ($v -eq '6/6') { $bons++ }; $detail += "$v($r$(if ($o -ne 'fait') { ", $o" }))"
            } catch { $detail += "exception $($_.Exception.Message)"; $null = Rattacher }
        }
        if ($n -eq 'NTFS' -and $regle -eq 'interne' -and $bons -lt $Tours) { $perdu = $true }
        Note "R|$regle|$n|$bons retraits sans perte sur $Tours|$($detail -join ' ; ')"
        if ($regle -eq 'usb' -and $n -notin 'NTFS', 'FAT32', 'exFAT') {
            if ($bons -ne $Tours) { $rate++; Note "ECHEC $n : perte apres fermeture" }
            $p = Start-Process "$Kit\apfshfs-disk.exe" 'V: /C' -PassThru -Wait -WindowStyle Hidden; if ($p.ExitCode) { $rate++ }; Note "   $n, verification du volume : code $($p.ExitCode)"
        }
    }
}
if (-not $perdu) { Note 'ECHEC essai sans valeur : NTFS en regle interne n''a rien perdu'; $rate++ }
Note "FIN : $rate echec(s)"; exit [Math]::Min($rate, 1)

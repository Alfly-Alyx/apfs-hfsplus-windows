# Commun aux essais de taille sous BitLocker. Apres commun.ps1 et taille-commun.ps1.
$mot = ConvertTo-SecureString "Zz9-$([guid]::NewGuid())" -AsPlainText -Force
function Etat($d) { $v = Get-BitLockerVolume $d; "$($v.VolumeStatus) $($v.LockStatus) $($v.CapacityGB) Go ; vu $([T]::Taille($d)) ; partition $((Partition $d))" }
$secours = @{}
function Attendre($d) { for ($i = 0; $i -lt 20 -and [Cle]::Infos("$d\") -match 'erreur'; $i++) { Start-Sleep -Milliseconds 250 } }
function Rouvrir($d) {       # par la cle de recuperation, puis de nouveau par le mot de passe
    Retrouver $d; Voir "$d verrouille apres branchement" { "$((Get-BitLockerVolume $d).LockStatus)" } 'Locked'
    Voir "$d ouvert par la cle de recuperation" { Unlock-BitLocker -MountPoint $d -RecoveryPassword $secours[$d] -ErrorAction Stop | Out-Null; Attendre $d; Contenu $d } '0 faux, 0 en trop'
    Retrouver $d; Voir "$d ouvert par le mot de passe" { Unlock-BitLocker -MountPoint $d -Password $mot -ErrorAction Stop | Out-Null; Attendre $d; "$((Get-BitLockerVolume $d).LockStatus)" } 'Unlocked'
}
# Reduire en vrai, et comparer les copies des cles juste avant et juste apres.
function Reduire($d, $mo, $couper) {
    $a = [T]::Copies($d); $env:HFSP_BITLOCKER = 1; $r = Tailler $d $mo $couper; $env:HFSP_BITLOCKER = $null; $b = [T]::Copies($d); Note "   copies : $b"
    Voir "$d reduire a $mo $couper : trois copies des cles identiques, a leur place" { ($a -eq $b) -and $b -notmatch 'HORS|SANS|erreur|pas|etendue' }; $r
}
function Ecrit($d) { try { [IO.File]::WriteAllBytes("$d\essai.tmp", [byte[]]::new(9000)); [IO.File]::Delete("$d\essai.tmp"); 'oui' } catch { "non, $($_.Exception.InnerException.Message)" } }
$marque = 'MARQUE-EN-CLAIR-'
function Bde($d) { $t = manage-bde.exe -status $d | Out-String; $c = [regex]::Match($t, 'Percentage Encrypted:\s*(\S+)').Groups[1].Value; $p = [regex]::Match($t, 'Protection Status:\s*(Protection \w+)').Groups[1].Value; $s = [regex]::Match($t, 'Conversion Status:\s*(.+?)\s*[\r\n]').Groups[1].Value; "$c $p, $s" }
function Marquer($d, $g, $mo) { $o = [Text.Encoding]::ASCII.GetBytes($marque * 65536); foreach ($i in 1..$mo) { try { Garder $d "marque$g-$i.bin" $o } catch { Remove-Item "$d\marque$g-$i.bin" -ErrorAction SilentlyContinue; $h.Remove("$d\marque$g-$i.bin"); break } } }
function Demarquer($d, $g, $garder = 0) { $t = @($h.Keys | Where-Object { $_.StartsWith("$d\marque$g-") } | Sort-Object { [int]($_ -replace '^.*-(\d+)\.bin$', '$1') }); foreach ($f in $t[0..($t.Count - 1 - $garder)]) { Remove-Item $f; $h.Remove($f) } }
function Tout($d, $quoi, $mo) {
    if ($mo) { Voir "$d $quoi : partition" { Partition $d } ([int64]$mo * $M) }
    Voir "$d $quoi : BitLocker complet, ecriture" { "$((Get-BitLockerVolume $d).VolumeStatus) $(Ecrit $d)" } 'FullyEncrypted oui'
    Voir "$d $quoi : manage-bde" { (Bde $d) -replace '^100[.,]0%', '100%' -replace 'Used Space Only Encrypted', 'Fully Encrypted' } '100% Protection On, Fully Encrypted'
    Voir "$d $quoi : contenu" { Contenu $d } '0 faux, 0 en trop'; Voir "$d $quoi : verification" { Sain $d } 0
    Voir "$d $quoi : rien en clair sur le disque physique" { [T]::EnClair($d, $marque) } '0 0'
}

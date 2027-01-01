# Volume chiffre trop abime pour etre monte, donc pour etre deverrouille : la reparation demande elle-meme le mot de passe.
# Le kit contient secours.tgz : secours.vhdx (volume chiffre, mot de passe mdp, tables des objets du conteneur cassees) et v.txt (son contenu).
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\fenetres.ps1"
tar -xf "$Kit\secours.tgz" -C C:\essai
. Poser
$attendu = @(Get-Content C:\essai\v.txt -Encoding UTF8).Count
$deja = [IO.DriveInfo]::GetDrives().Name; Disque secours 'attach vdisk' | Out-Null; Start-Sleep 5
$neuf = @([IO.DriveInfo]::GetDrives().Name | Where-Object { $_ -notin $deja }); Note "   lettre donnee par Windows : $neuf"
Voir 'changer la lettre d''un volume abime' { Get-Partition -DiskNumber (Get-DiskImage C:\essai\secours.vhdx).Number | Select-Object -First 1 | Set-Partition -NewDriveLetter P -ErrorAction Stop; Start-Sleep 1; [Cle]::Infos('P:\') -notmatch 'erreur [23]$' }     # diskpart ne voit pas une partition au type d'Apple (lettres.ps1)
$P = if ([Cle]::Infos('P:\') -match 'erreur [23]$') { "$neuf".Substring(0, 2) } else { 'P:' }
Note "   $([Cle]::Infos("$P\"))"; Voir 'annonce abime' { [Cle]::Sale("$P") } '1'; Voir 'rien de lisible avant' { "$(Lister "$P")" -match 'erreur|^0$' }
$avant = [Cle]::Disque("$P", '')
function Demander($arg, $touches) {
    $p = Start-Process "$Kit\apfshfs-disk.exe" $arg -PassThru -NoNewWindow -RedirectStandardOutput C:\essai\s.txt; $null = $p.Handle
    foreach ($t in $touches) { if ($t -eq 'ECHAP') { $h = Fenetre; Note "   $(Dire $h)"; Photo 'demande'; Touche $h '{ESC}'; Partie $h } else { Note "   $(Saisir $t)" } }
    if (-not $p.WaitForExit(60000)) { Photo 'bloque'; $p.Kill(); return 'trop long' }
    Note "   $((Get-Content C:\essai\s.txt -Raw) -replace "`0", '' -replace '\s+', ' ')"; $p.ExitCode
}
Voir 'demande annulee : rien de fait' { Demander "$P /F" @('ECHAP') } 3
Voir 'pas un octet ecrit' { [Cle]::Disque("$P", '') -eq $avant }
Voir 'mauvais mot de passe, puis le bon : controle seul' { Demander "$P /C" @('faux', 'mdp') } 3
Voir 'toujours pas un octet ecrit' { [Cle]::Disque("$P", '') -eq $avant }
Voir 'repare' { Demander "$P /F" @('mdp') } 1
Voir 'ouvert apres la reparation, contenu exact' { [Cle]::Liste("$P", 'C:\essai\v.txt', './') } "$attendu 0"
Voir 'ecriture possible' { Creer "$P\neuf.txt" } 'ecrit'
Voir 'plus annonce abime' { [Cle]::Sale("$P") } '0'
Disque secours 'detach vdisk' | Out-Null; Start-Sleep 1; Disque secours 'attach vdisk' | Out-Null; Start-Sleep 3
Voir 'verrouille au branchement suivant' { Lister "$P" } 'erreur 6002'
Voir 'mot de passe d''avant' { [Cle]::Ouvrir("\\.\$P", 'mdp') } 'fait'
Voir 'contenu' { [Cle]::Liste("$P", 'C:\essai\v.txt', './') } "$attendu 0"
Lancer "$Kit\apfshfs-disk.exe" "$P /C"; Voir 'sain' { $script:code } 0
Set-Location C:\essai; '<<<PNG'; [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\essai\demande.png'), 'InsertLineBreaks'); 'PNG>>>'
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

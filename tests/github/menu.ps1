# Essai de la creation d'un volume APFS a mot de passe par la commande format, et du clic droit d'un lecteur, avec la vraie fenetre de Windows.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\fenetres.ps1"
$mdp = "Essai 42 $([char]0xE9)"
. Installer
@('create vdisk file=C:\essai\k.vhdx maximum=300 type=expandable', 'attach vdisk', 'create partition primary size=200', 'assign letter=K', 'create partition primary', 'assign letter=L') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1

Note '== format X: /fs:APFSCRYPT'
Voir 'volume cree' { Formater 'K: /fs:APFSCRYPT /q /v:Coffre /y' @("$mdp", "$mdp") } 0
Voir 'nom et format' { [Cle]::Infos('K:\') -replace ' lecture seule', '' } 'APFS Coffre'
Voir 'verrouille' { [Cle]::Etat('K:') } '1 0'
Voir 'contenu refuse' { Lister 'K:' } 'erreur 6002'
Voir 'mauvais mot de passe' { [Cle]::Ouvrir('K:\', 'autre') } 'erreur 86'
Voir 'bon mot de passe' { [Cle]::Ouvrir('K:\', $mdp) } 'fait'
Voir 'deverrouille' { [Cle]::Etat('K:') } '0 1'
Voir 'vide' { Lister 'K:' } 0
New-Item -ItemType Directory K:\d | Out-Null; $garde = @{}
1..60 | ForEach-Object { [IO.File]::WriteAllBytes("K:\d\$_.bin", (Octets (3000 * $_) $_)); $garde["K:\d\$_.bin"] = Hache "K:\d\$_.bin" }
[IO.File]::WriteAllText('K:\d\marque.txt', ('MARQUE-EN-CLAIR-' * 20000)); $garde['K:\d\marque.txt'] = Hache 'K:\d\marque.txt'
Lancer "$Kit\apfshfs-disk.exe" 'K: /C'; Voir 'sain apres ecriture' { $script:code } 0
function Contenu { @($garde.Keys | Where-Object { (Hache $_) -ne $garde[$_] }).Count }

Note '== clic droit'
$sh = New-Object -ComObject Shell.Application
function Clics($d) { @($sh.Namespace(17).ParseName("$d\").Verbs() | ForEach-Object { $_.Name -replace '&', '' } | Where-Object { $_ -match '^(Lock|Unlock\.\.\.|Verrouiller|D.verrouiller\.\.\.)$' }) -join ',' }
function Clic($d, $nom) { $v = $sh.Namespace(17).ParseName("$d\").Verbs() | Where-Object { ($_.Name -replace '&', '') -match "^$nom" } | Select-Object -First 1; if ($v) { $v.DoIt() }; [bool]$v }
Note "   $(@($sh.Namespace(17).ParseName('K:\').Verbs() | ForEach-Object { $_.Name }) -join ' | ')"
Voir 'C: aucune entree' { Clics 'C:' } ''
Voir 'K: verrouiller seulement' { Clics 'K:' } 'Lock'
$x = [IO.File]::OpenRead('K:\d\1.bin')
Voir 'fichier ouvert : refuse par le driver' { [Cle]::Fermer('K:') } 'erreur 5'
Voir 'verrouiller, fichier ouvert' { Clic 'K:' 'Lock' }
$f = Fenetre; Start-Sleep 1; $m = if ($f -ne 0) { Dire $f }; Note "   $m"; Photo 'refus'; Voir 'message qui le dit' { $m -match 'still open' }; if ($f -ne 0) { Touche $f '{ENTER}'; Partie $f }
Voir 'toujours deverrouille' { [Cle]::Etat('K:') } '0 1'
$x.Close()
Start-Process explorer.exe 'K:\d'; Start-Sleep 4        # un dossier ouvert dans l'Explorateur ne doit pas empecher de verrouiller
Voir 'verrouiller' { Clic 'K:' 'Lock' }
for ($i = 0; $i -lt 16 -and [Cle]::Etat('K:') -ne '1 0'; $i++) { Start-Sleep -Milliseconds 500 }
Voir 'reverrouille' { [Cle]::Etat('K:') } '1 0'; Voir 'contenu de nouveau refuse' { Lister 'K:' } 'erreur 6002'
Voir 'rien en clair sur le disque' { [Cle]::Disque('K:', 'MARQUE-EN-CLAIR-') } '0'
Voir 'K: deverrouiller seulement' { Clics 'K:' } 'Unlock...'
Voir 'deverrouiller' { Clic 'K:' 'Unlock' }
Note "   $(Saisir 'pas celui-la' 'menu1')"
Voir 'encore verrouille' { [Cle]::Etat('K:') } '1 0'
$m = Saisir $mdp 'menu2'; Note "   $m"
Voir 'la fenetre dit que le mot de passe est faux' { $m -match 'incorrect' }
for ($i = 0; $i -lt 10 -and [Cle]::Etat('K:') -ne '0 1'; $i++) { Start-Sleep -Milliseconds 500 }
Voir 'ouvert' { [Cle]::Etat('K:') } '0 1'; Voir 'contenu intact' { Contenu } 0
# L'Explorateur relit le dossier reste ouvert : comme le clic droit, insister quelques secondes.
Voir 'verrouiller, dossier ouvert dans l''Explorateur' { for ($i = 0; $i -lt 10; $i++) { $r = [Cle]::Fermer('K:'); if ($r -ne 'erreur 5') { break }; Start-Sleep -Milliseconds 300 }; Note "   refus avant : $i"; $r } 'fait'
Voir 'verrouiller deux fois' { [Cle]::Fermer('K:') } 'erreur 87'
Clic 'K:' 'Unlock' | Out-Null; $f = Fenetre; Start-Sleep 1; if ($f -ne 0) { Touche $f '{ESC}'; Partie $f }; Voir 'renoncer' { $f -ne 0 -and [Ecran]::Fenetre() -eq 0 }
Voir 'renoncer ne change rien' { [Cle]::Etat('K:') } '1 0'

Note '== sans etre administrateur'
$m = "Zz9!$([guid]::NewGuid())"; New-LocalUser simple -Password (ConvertTo-SecureString $m -AsPlainText -Force) | Out-Null; Add-LocalGroupMember Users simple -ErrorAction SilentlyContinue
New-Item -ItemType Directory C:\simple | Out-Null; icacls C:\simple /grant 'simple:(OI)(CI)F' | Out-Null
$source = [regex]::Match((Get-Content "$Kit\commun.ps1" -Raw), "(?s)Add-Type @'\r?\n(.*?)\r?\n'@").Groups[1].Value
Add-Type $source -OutputAssembly C:\simple\cle.dll -ErrorAction SilentlyContinue
@'
Add-Type -Path C:\simple\cle.dll; $m = "Essai 42 $([char]0xE9)"
$a = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')
"$a $([Cle]::Etat('K:')) $([Cle]::Ouvrir('K:\', 'faux')) $([Cle]::Ouvrir('K:\', $m)) $((Get-Item K:\d\2.bin).Length) $([Cle]::Cles('K:')) $([Cle]::Fermer('K:')) $([Cle]::Etat('K:'))" | Set-Content C:\simple\r.txt
'@ | Set-Content C:\simple\s.ps1 -Encoding utf8
$c = New-Object Management.Automation.PSCredential '.\simple', (ConvertTo-SecureString $m -AsPlainText -Force)
Start-Process powershell.exe '-NoProfile -ExecutionPolicy Bypass -File C:\simple\s.ps1' -Credential $c -WorkingDirectory C:\simple -Wait -ErrorAction SilentlyContinue
$r = Get-Content C:\simple\r.txt -Raw -ErrorAction SilentlyContinue; Note "   $r"
Voir 'compte simple : ouvre avec le mot de passe, sans pouvoir lire la cle, puis verrouille' { $r -match '^False 1 0 erreur 86 fait 6000 (ouverture, )?erreur \d+ 0 fait 1 0' }

Note '== formatages refuses'
Voir 'renoncer au mot de passe' {
    $p = Start-Process cmd.exe '/c format.com L: /fs:APFSCRYPT /q /v:Non /y < C:\essai\oui.txt > C:\essai\f.txt 2>&1' -PassThru; $null = $p.Handle
    $f = Fenetre; Start-Sleep 1; if ($f -ne 0) { Touche $f '{ESC}' }; if (-not $p.WaitForExit(20000)) { taskkill /t /f /pid $p.Id | Out-Null }; Note "   $((Get-Content C:\essai\f.txt -Raw) -replace '\s+', ' ')"; $p.ExitCode -ne 0 }

Note '== desinstallation'
'select vdisk file=C:\essai\k.vhdx', 'detach vdisk' | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null
$p = Start-Process "$env:ProgramFiles\ApfsHfs\Desinstaller.exe" '/S' -PassThru -Wait; Start-Sleep 4
Voir 'clic droit et format retires' { "$(Test-Path 'HKLM:\Software\Classes\Drive\shellex\ContextMenuHandlers\ApfsHfs') $(Test-Path 'HKLM:\Software\Classes\CLSID\{5D1C0F6B-8A3E-4C57-9B1D-2E7F4A6C9035}')" } 'False False'
Set-Location C:\essai; tar -czf retour.tgz k.vhdx $(Get-ChildItem *.png | ForEach-Object Name)
'<<<DISQUE'; [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\essai\retour.tgz'), 'InsertLineBreaks'); 'DISQUE>>>'
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

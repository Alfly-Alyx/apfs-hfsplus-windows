# Reserve aux essais : met le driver en place et le retire avec les commandes du README, telles quelles. Le kit contient README.md, et
# les fichiers a installer dans pilote\. $Kit vient de l'appelant, avec Voir et Note.
function Commandes($titre, $fin) {       # blocs powershell de cette partie du README
    $t = [IO.File]::ReadAllText("$Kit\README.md") -replace "`r", ''
    $a = $t.IndexOf("`n$titre`n"); $b = if ($a -ge 0) { $t.IndexOf("`n$fin", $a + $titre.Length) }
    if ($a -lt 0 -or $b -lt 0) { throw "README : $titre introuvable" }
    [regex]::Matches($t.Substring($a, $b - $a), '(?s)```powershell\n(.*?)\n```') | ForEach-Object { $_.Groups[1].Value }
}
function Suivre($blocs) { foreach ($b in $blocs) { . ([scriptblock]::Create($b)) 2>&1 | ForEach-Object { if ($_ -is [Management.Automation.ErrorRecord]) { "erreur : $_"; $script:erreurs++ } else { "$_" } } | Where-Object { $_ -match '\S' } | ForEach-Object { Note "   $_" } } }
# Version fixe de VolFormat et son empreinte : chkdsk et le formatage passent par lui.
function PoserVolFormat {
    $f = 'C:\essai\VolFormat-setup.exe'; $ProgressPreference = 'SilentlyContinue'; [Net.ServicePointManager]::SecurityProtocol = 'Tls12'
    if (Test-Path "$Kit\VolFormat-setup.exe") { Copy-Item "$Kit\VolFormat-setup.exe" $f } else { Invoke-WebRequest 'https://github.com/Alfly-Alyx/VolFormat/releases/download/v1.1/VolFormat-setup.exe' -UseBasicParsing -OutFile $f }
    if ((Get-FileHash $f -Algorithm SHA256).Hash -ne 'cd63ab86bc045abc18fac3c3b4c89a22dec5d07de55866503b1b6a923e92e166') { Voir 'VolFormat attendu' { $false }; return }
    Start-Process $f '/S' -Wait; Voir 'VolFormat en place' { Test-Path "$env:ProgramFiles\VolFormat\VolFormat.exe" }
}
function Poser {
    Import-Certificate "$Kit\essai.cer" -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    try { Import-Certificate "$Kit\essai.cer" -CertStoreLocation Cert:\LocalMachine\TrustedPublisher -ErrorAction Stop | Out-Null } catch { Note "   editeur approuve : $_ ; $(certutil -addstore TrustedPublisher "$Kit\essai.cer" | Select-Object -Last 1)" }        # refuse a la session de la machine virtuelle
    # Verificateur de pilotes, sans redemarrage : une faute de memoire ou de verrou arrete la machine.
    verifier /volatile /flags 0x9BB /adddriver apfshfsd.sys | Out-Null
    PoserVolFormat
    $script:erreurs = 0; $c = @(Commandes '## Install' '### ')
    Push-Location "$Kit\pilote"; Suivre $c; Pop-Location
    Voir 'commandes d installation du README' { "$($c.Count) $script:erreurs" } '5 0'
    if ((sc.exe query apfshfsd | Out-String) -notmatch 'RUNNING') { Note 'ARRET pilote non charge'; exit 1 }
    Note 'OK    pilote charge'
}
# Le driver reste charge jusqu'au redemarrage, que ces essais n'ont pas : son fichier et ceux en service peuvent rester.
function Retirer {
    $script:erreurs = 0; $c = @(Commandes '### Update or uninstall' '## ')
    Suivre $c[0]; Voir 'commandes de retrait du README' { "$($c.Count) $script:erreurs" } '2 0'
    Suivre $c[1]
}

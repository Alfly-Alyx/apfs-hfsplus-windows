# Installe VolFormat depuis GitHub s'il est absent. Lance par l'installateur du pilote.
# Codes : 0 present ou installe, 1 telechargement impossible, 2 fichier refuse, 3 installation ratee.
param([Parameter(Mandatory = $true)][string]$Dossier)   # reserve aux administrateurs
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$fr = (Get-UICulture).TwoLetterISOLanguageName -eq 'fr'
function Dire($francais, $anglais) { if ($fr) { $francais } else { $anglais } }
$nom = 'VolFormat-setup.exe'
# Version fixe et son empreinte, comme le demande docs/adding-a-filesystem.md de VolFormat.
$version = '1.0.1'
$attendu = 'f04a837def155709ca5b3a8fea1d11fdeef5083f2708d68b9289eea0871e141d'    # SHA-256 publie avec cette version
$adresse = "https://github.com/Alfly-Alyx/VolFormat/releases/download/v$version/$nom"

function Present {
    $c = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\VolFormat' -ErrorAction SilentlyContinue
    return [bool]($c -and $c.DisplayVersion)
}

if (Present) { Dire 'VolFormat est deja installe.' 'VolFormat is already installed.'; exit 0 }
$fichier = Join-Path $Dossier $nom
$code = 3       # aussi pour une erreur imprevue
try {
    if ($attendu -notmatch '^[0-9a-f]{64}$') { Dire 'Aucune version de VolFormat n''est encore enregistree dans cet installateur.' 'No version of VolFormat is recorded in this installer yet.'; $code = 2; return }
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest $adresse -UseBasicParsing -TimeoutSec 120 -OutFile $fichier
    } catch { Dire "Telechargement impossible : $($_.Exception.Message)" "Download failed: $($_.Exception.Message)"; $code = 1; return }
    $empreinte = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($fichier))) -replace '-', ''
    if ($empreinte -ne $attendu) { Dire 'Le fichier telecharge est abime ou modifie : il n''est pas execute.' 'The downloaded file is damaged or modified: it is not run.'; $code = 2; return }
    try { $p = Start-Process $fichier '/S' -Wait -PassThru }
    catch { Dire "Lancement impossible : $($_.Exception.Message)" "Could not start: $($_.Exception.Message)"; $code = 3; return }
    if ($p.ExitCode -or -not (Present)) { Dire "L'installation de VolFormat a echoue (code $($p.ExitCode))." "The installation of VolFormat failed (code $($p.ExitCode))."; $code = 3; return }
    Dire "VolFormat $version est installe." "VolFormat $version is installed."; $code = 0
} finally {
    Remove-Item -LiteralPath $fichier -Force -ErrorAction SilentlyContinue
    exit $code
}

# Installe VolFormat depuis GitHub s'il est absent ou plus ancien que $version. Lance par l'installateur du pilote.
# Codes : 0 present ou installe, 1 telechargement impossible, 2 fichier refuse, 3 installation ratee.
param([Parameter(Mandatory = $true)][string]$Dossier)   # reserve aux administrateurs
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$fr = (Get-UICulture).TwoLetterISOLanguageName -eq 'fr'
function Dire($francais, $anglais) { if ($fr) { $francais } else { $anglais } }
$nom = 'VolFormat-setup.exe'
# Version fixe et son empreinte, comme le demande docs/adding-a-filesystem.md de VolFormat.
$version = '1.1'
$attendu = 'cd63ab86bc045abc18fac3c3b4c89a22dec5d07de55866503b1b6a923e92e166'    # SHA-256 publie avec cette version
$adresse = "https://github.com/Alfly-Alyx/VolFormat/releases/download/v$version/$nom"

function Lue { (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\VolFormat' -ErrorAction SilentlyContinue).DisplayVersion }
# Vrai si $v est la version de cet installateur ou une plus recente. Un numero illisible compte comme tel : ne rien remplacer dans le doute.
function Assez($v) {
    if (-not $v) { return $false }
    if ($v -notmatch '^\d{1,9}(\.\d{1,9}){0,3}$') { return $true }
    $a = @($v.Split('.') | ForEach-Object { [int]$_ }) + 0, 0, 0; $b = @($version.Split('.') | ForEach-Object { [int]$_ }) + 0, 0, 0
    for ($i = 0; $i -lt 4; $i++) { if ($a[$i] -ne $b[$i]) { return $a[$i] -gt $b[$i] } }
    return $true
}

$avant = Lue
if (Assez $avant) { Dire "VolFormat $avant est deja installe." "VolFormat $avant is already installed."; exit 0 }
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
    if ($p.ExitCode -or -not (Assez (Lue))) { Dire "L'installation de VolFormat a echoue (code $($p.ExitCode))." "The installation of VolFormat failed (code $($p.ExitCode))."; $code = 3; return }
    Dire "VolFormat $version est installe." "VolFormat $version is installed."; $code = 0
} finally {
    Remove-Item -LiteralPath $fichier -Force -ErrorAction SilentlyContinue
    # La mise a jour a echoue, mais l'ancienne version est toujours la : nos formats s'y ajoutent quand meme.
    if ($code -and (Lue)) { Dire "VolFormat $(Lue) reste en place." "VolFormat $(Lue) stays in place."; $code = 0 }
    exit $code
}

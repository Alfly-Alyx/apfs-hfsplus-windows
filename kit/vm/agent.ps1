# Dans la machine d'essai, a chaque demarrage : execute ce que rempli.py envoie par le port serie, une ligne en base64 a la fois, et rend le texte produit.
$Kit = 'C:\kit'; $ProgressPreference = 'SilentlyContinue'; $notes = ''; $Coupes = $true
$port = New-Object IO.Ports.SerialPort COM1, 115200; $port.ReadBufferSize = 65536; $port.NewLine = "`n"; $port.Open()
$ici = [Threading.Thread]::CurrentThread; $ici.CurrentCulture = 'en-US'; $ici.CurrentUICulture = 'en-US'
function Note($m) { $script:notes += "$m`n" }
if (-not (Test-Path $Kit\script.txt)) { try {
    # Au demarrage, Windows ne sait pas encore dire sur quelle machine il est ; commun.ps1 s'arreterait la.
    for ($i = 0; $i -lt 120 -and -not (Get-CimInstance Win32_ComputerSystem -ErrorAction SilentlyContinue).Model; $i++) { Start-Sleep 1 }
    $dit = . "$Kit\commun.ps1" 6>&1; if (-not (Get-Command Voir -ErrorAction SilentlyContinue)) { throw "commun.ps1 : $dit ($i s)" }
    . "$Kit\rempli-outils.ps1"
    function Note($m) { $script:notes += "$m`n" }
    if (-not (Get-Service apfshfsd -ErrorAction SilentlyContinue)) {
        Import-Certificate "$Kit\essai.cer" -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
        Push-Location "$Kit\pilote"; Suivre @(Commandes '## Install' '### ')[0, 1]; Pop-Location
    }
    if (-not (Test-Path C:\essai\mot.txt)) { $env:ESSAI_MOT | Set-Content C:\essai\mot.txt }        # un mot par machine, garde entre deux demarrages
    $env:ESSAI_MOT = (Get-Content C:\essai\mot.txt).Trim(); $mot = ConvertTo-SecureString $env:ESSAI_MOT -AsPlainText -Force
    Start-Service BDESVC -ErrorAction SilentlyContinue; Import-Module BitLocker -WarningAction SilentlyContinue
} catch { Note "erreur : $_" } }
# Un seul disque de donnees, le deuxieme ; sa partition commence a 1 Mio, comme les autres essais.
function Numero { (Get-Disk | Where-Object { "$($_.SerialNumber)".Trim() -eq 'DONNEES' }).Number }
function Lettre {
    for ($i = 0; $i -lt 60 -and $null -eq (Numero); $i++) { Start-Sleep -Milliseconds 500 }; $n = Numero; $d = Get-Disk -Number $n
    if ($d.IsOffline) { Set-Disk -Number $n -IsOffline $false }; if ($d.IsReadOnly) { Set-Disk -Number $n -IsReadOnly $false }
    if ($d.PartitionStyle -eq 'RAW') { Initialize-Disk -Number $n -PartitionStyle MBR; $null = New-Partition -DiskNumber $n -Offset 1MB -UseMaximumSize -DriveLetter V }
    for ($i = 0; $i -lt 60; $i++) {
        $p = Get-Partition -DiskNumber $n -ErrorAction SilentlyContinue | Select-Object -First 1
        if ("$($p.DriveLetter)" -eq 'V') { return }
        if ($p) { Set-Partition -DiskNumber $n -PartitionNumber $p.PartitionNumber -NewDriveLetter V -ErrorAction SilentlyContinue }; Start-Sleep -Milliseconds 500
    }
    Note "V: absent : $((Get-Partition -DiskNumber $n -ErrorAction SilentlyContinue | Out-String) -replace '\s+', ' ')"
}
function Partir { Set-Disk -Number (Numero) -IsOffline $true }
function Garder { $script:sommes.Keys | ForEach-Object { "$($script:sommes[$_])|$_" } | Set-Content C:\essai\sommes.txt -Encoding utf8; Write-VolumeCache C }
function Rappeler { $script:sommes = @{}; Get-Content C:\essai\sommes.txt -Encoding UTF8 | ForEach-Object { $a, $b = $_ -split '\|', 2; $script:sommes[$b] = $a } }
# Avant une coupure : lance l'activation, attend que le premier secteur change, puis $ms. $quand : masque, ou BitLocker.
function Partir-Activer($utile, $quand, $ms) {
    $p = Activer $utile; $t = [Diagnostics.Stopwatch]::StartNew()
    while ($t.ElapsedMilliseconds -lt 60000) { $q = Premier; if ($q -eq 'BitLocker' -or ($quand -eq 'masque' -and $q -eq 'masque')) { break }; Start-Sleep -Milliseconds 15 }
    Start-Sleep -Milliseconds $ms; "$(Premier), $(Etat)"
}
function Attendre-Fin { "$(Finir), $((Get-BitLockerVolume V:).EncryptionPercentage) %" }
# Un essai ordinaire (SCRIPT dans lancer-vm.sh), dans la session ouverte, ou les fenetres se voient. Suite rend ce qu'il a ecrit depuis la derniere fois.
function Essayer($nom) {
    for ($i = 0; $i -lt 180 -and -not (Get-Process explorer -ErrorAction SilentlyContinue); $i++) { Start-Sleep 1 }; Start-Sleep 5
    New-Item C:\essai -ItemType Directory -Force | Out-Null
    "@powershell -NoProfile -ExecutionPolicy Bypass -File $Kit\$nom -Kit $Kit > C:\essai\journal.txt 2>&1", '@(echo %errorlevel%) > C:\essai\fin.txt' | Set-Content $Kit\essai.cmd -Encoding ascii
    schtasks /create /f /tn essai /sc once /st 00:00 /ru Administrator /it /rl highest /tr "$Kit\essai.cmd"; schtasks /run /tn essai; $script:lu = 0
}
function Suite {
    $fini = Test-Path C:\essai\fin.txt; $f = [IO.File]::Open('C:\essai\journal.txt', 'Open', 'Read', 'ReadWrite'); $f.Position = $script:lu
    $b = [byte[]]::new([Math]::Min(200000, $f.Length - $f.Position)); $n = $f.Read($b, 0, $b.Length); $script:lu += $n; $reste = $f.Length - $script:lu; $f.Dispose()
    [Text.Encoding]::UTF8.GetString($b, 0, $n); if ($fini -and -not $reste) { "FINI $((Get-Content C:\essai\fin.txt).Trim())" }
}
$dump = @(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -ErrorAction SilentlyContinue).Count
# Code d'arret et parametres, en tete du vidage ; puis l'adresse fautive, dans le contexte du processeur.
foreach ($d in Get-ChildItem C:\Windows\Minidump\*.dmp -ErrorAction SilentlyContinue) { try {
    $x = [IO.File]::ReadAllBytes($d.FullName); Note "vidage $($d.Name), $($x.Length) octets : 0x$([BitConverter]::ToUInt32($x, 0x38).ToString('X')) ($((0..3 | ForEach-Object { '0x' + [BitConverter]::ToUInt64($x, 0x40 + 8 * $_).ToString('X') }) -join ', ')), rip 0x$([BitConverter]::ToUInt64($x, 0x348 + 0xF8).ToString('X'))"
} catch { Note "vidage $($d.Name) : $_" } }
$port.WriteLine("PRET $([Environment]::OSVersion.VersionString), $((sc.exe query apfshfsd | Select-String STATE) -replace '\s+', ' '), arrets du systeme $dump $($notes -replace '\s+', ' ')")
while ($true) {
    $l = $port.ReadLine().Trim(); if (-not $l) { continue }
    $notes = ''; $script:rate = 0
    try { $o = (. ([scriptblock]::Create([Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($l)))) 2>&1 | Out-String -Width 4000).Trim() } catch { $o = "ECHEC exception : $($_.Exception.Message)" }
    $port.WriteLine('R|' + [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes(("$notes`n$o").Trim())))
}

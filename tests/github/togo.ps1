# Memes refus sous BitLocker To Go, le format des cles USB, lisible par les anciens Windows : son premier secteur est different (is_bitlocker). Server 2022
# seulement : 2025 ne cree plus ces volumes.
param([string]$Kit)
if ([Environment]::OSVersion.Version.Build -ge 26100) { "0s FIN : sans objet sur cette version"; exit 0 }
$togo = $true
. "$Kit\bitlocker.ps1" -Kit $Kit

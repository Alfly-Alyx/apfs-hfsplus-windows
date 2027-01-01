# rempli.ps1, le disque debranche a tout moment.
param([string]$Kit)
& "$Kit\rempli.ps1" -Kit $Kit -Coupes
exit $LASTEXITCODE

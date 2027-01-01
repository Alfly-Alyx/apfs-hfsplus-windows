param([string]$Kit)
& "$Kit\refus.ps1" -Kit $Kit -Refus coupure; exit $LASTEXITCODE

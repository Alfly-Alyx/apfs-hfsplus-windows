# Disques retires pendant que des programmes ecrivent : voir fuites-noyau.ps1.
param([string]$Kit)
& "$Kit\fuites-noyau.ps1" -Kit $Kit -Retraits
exit $LASTEXITCODE

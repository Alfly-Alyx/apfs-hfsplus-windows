@echo off
rem Essai complet, environ 10 minutes : installe, formate et abime des disques virtuels, repare, puis retire le pilote.
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs cmd -ArgumentList '/k \"\"%~f0\"\"'" & exit /b)
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File essai.ps1 -Kit "%~dp0." > resultat.txt 2>&1
findstr /c:"ECHEC" /c:"FIN" /c:"ARRET" resultat.txt
echo Full result / Resultat complet : %~dp0resultat.txt

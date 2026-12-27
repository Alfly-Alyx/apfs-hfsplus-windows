@echo off
rem Autorise les pilotes signes pour les tests, puis redemarre. Dans une machine virtuelle seulement.
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs cmd -ArgumentList '/k \"\"%~f0\"\"'" & exit /b)
cd /d "%~dp0"
certutil -f -addstore Root essai.cer >nul && certutil -f -addstore TrustedPublisher essai.cer >nul || (echo Certificate refused / Certificat refuse. & exit /b 1)
bcdedit /set testsigning on || (echo First disable Secure Boot in the virtual machine. / Desactivez d'abord le demarrage securise ^(Secure Boot^) de la machine virtuelle. & exit /b 1)
echo Restart in 10 seconds, then run 2-essai.cmd / Redemarrage dans 10 secondes, ensuite 2-essai.cmd
shutdown /r /t 10

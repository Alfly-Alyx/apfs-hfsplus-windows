@echo off
rem Ajoute APFS, HFS+ et HFS a VolFormat. A lancer en administrateur.
rem apfshfs-format.dll doit etre a cote de ce fichier, dans un dossier reserve aux administrateurs.
rem "enregistrer.cmd retirer" les enleve.
setlocal
set K=HKLM\SOFTWARE\VolFormat\FileSystems
set B=512 1024 2048 4096 8192 16384 32768 65536
if /i "%~1"=="retirer" goto retirer
call :ajoute "APFS" "4096" 255 || exit /b 1
call :ajoute "APFS case-sensitive" "4096" 255 || exit /b 1
for %%f in ("HFS+" "HFS+ journaled" "HFSX" "HFSX journaled") do call :ajoute %%f "%B%" 255 || exit /b 1
call :ajoute "HFS" "%B%" 27 || exit /b 1
exit /b 0
:ajoute
reg add "%K%\%~1" /v Library /t REG_SZ /d "%~dp0apfshfs-format.dll" /f >nul || exit /b 1
reg add "%K%\%~1" /v BlockSizes /t REG_SZ /d "%~2" /f >nul || exit /b 1
reg add "%K%\%~1" /v LabelMax /t REG_DWORD /d %3 /f >nul || exit /b 1
exit /b 0
:retirer
for %%f in ("APFS" "APFS case-sensitive" "HFS+" "HFS+ journaled" "HFSX" "HFSX journaled" "HFS") do reg delete "%K%\%%~f" /f >nul 2>&1
exit /b 0

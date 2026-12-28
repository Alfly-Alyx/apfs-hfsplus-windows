APFS & HFS+ for Windows: test in a Windows 10 or 11 (x64) virtual machine                     (francais plus bas)

Virtual machine only. Take a snapshot of the machine before you start.
Secure Boot disabled, Internet connection to download VolFormat.

1. Copy this folder into the virtual machine, for example to the Desktop.
2. Run 1-preparer.cmd: it enables test signing, then restarts.
3. Run 2-essai.cmd: about 10 minutes. The result is in resultat.txt; its last line gives the number of failures (echecs).
   If the machine stops on a blue screen, keep the code shown and C:\Windows\Minidump.
4. Restart, then run ApfsHfs-setup.exe to keep the driver installed and try it by hand:
   - format a second virtual disk as APFS or HFS+ with VolFormat, copy files to it, restart:
     the disk must come back by itself, with the same letter;
   - detach that disk during a copy, then attach it again: the files already copied must be intact;
   - encrypted volume: as administrator, format X: /fs:APFSCRYPT /q /v:Test, where X: is the second virtual disk; then right-click the
     drive, Lock, Unlock... with the password.

The driver is test-signed only. Do not install it on a PC in use.

----------------------------------------------------------------------------------------------------

APFS & HFS+ for Windows : essai dans une machine virtuelle Windows 10 ou 11 (x64)

A faire dans une machine virtuelle seulement. Prenez un instantane de la machine avant de commencer.
Demarrage securise (Secure Boot) desactive, connexion a Internet pour telecharger VolFormat.

1. Copier ce dossier dans la machine virtuelle, par exemple sur le Bureau.
2. Lancer 1-preparer.cmd : autorise la signature de test, puis redemarre.
3. Lancer 2-essai.cmd : environ 10 minutes. Le resultat est dans resultat.txt ; la derniere ligne donne le nombre d'echecs.
   Si la machine s'arrete sur un ecran bleu, garder le code affiche et C:\Windows\Minidump.
4. Redemarrer, puis lancer ApfsHfs-setup.exe pour garder le pilote installe et l'essayer a la main :
   - formater un second disque virtuel en APFS ou HFS+ avec VolFormat, y copier des fichiers, redemarrer :
     le disque doit revenir seul, avec la meme lettre ;
   - debrancher ce disque pendant une copie, le rebrancher : les fichiers deja copies doivent etre intacts ;
   - volume chiffre : en administrateur, format X: /fs:APFSCRYPT /q /v:Essai, ou X: est le second disque virtuel ; puis clic droit sur le
     lecteur, Verrouiller, Deverrouiller... avec le mot de passe.

Le pilote est signe pour les tests seulement. Ne pas l'installer sur un PC utilise.

# APFS & HFS+ for Windows

[English](README.md) | Français

Pilote noyau Windows 10/11 (x64) pour APFS, HFS+, HFSX et HFS : lecture, écriture, réparation, TRIM, défragmentation,
montage automatique, et formatage par VolFormat. Licence GPL-2.0 seule. En essai : voir Limites.
Découpage d'après Ext4Fsd ; tables Unicode adaptées de Linux (`fs/hfsplus`).

- `core/` : lecture, écriture et journal, sans appel au système (compilée aussi sous Linux pour les tests).
- `driver/` : pilote. `HKLM\SYSTEM\CurrentControlSet\Services\apfshfsd\Parameters`, `ReadOnly` = 1 (DWORD) : aucune écriture.
- `format/` : `apfshfs-format.dll`, bibliothèque pour VolFormat ; `format/volformat/` vient de VolFormat (MIT) ; `format/apfs/` vient d'apfsprogs (mkapfs, GPL-2.0).
- `format/commande.c` : `uapfscrypt.dll`, pour la commande `format` de Windows (volumes APFS chiffrés).
- `outils/` : `apfshfs-disk.exe` (entretien), les DLL de chkdsk et `apfshfs-menu.dll` (clic droit) ; `setup/` : installateur.
- `tests/` : images, pannes simulées, et essai complet sous Windows (`tests/github`, `tests/vm`).

Compiler : `./build.sh` (clang, mingw-w64) ; `ESSAI=1` ajoute les traces et réglages d'essai, à ne pas distribuer.
Essai sous Windows : `tests/github/lancer.sh DOSSIER_DU_KIT` pousse un kit seul dans la branche `essais`, qui lance une
machine `windows-2022` de GitHub (gratuite pour un dépôt public ; quelques minutes).

## Formater
Le formatage passe par [VolFormat](https://github.com/Alfly-Alyx/VolFormat). `apfshfs-format.dll` y ajoute
APFS, APFS case-sensitive, HFS+, HFS+ journaled, HFSX, HFSX journaled et HFS.
Pour ajouter un format : une fonction de création, une de relecture et une ligne dans `Formats[]`.

## Volumes chiffrés
- **Déverrouiller, verrouiller** : clic droit sur le lecteur, « Déverrouiller... » ou « Verrouiller ». Le mot de passe se tape dans la fenêtre de Windows ; il n'est jamais gardé, ni écrit dans un journal. Il suffit, sans être administrateur. Le volume reste ensuite ouvert pour tous les comptes du PC, jusqu'à ce qu'il soit verrouillé, éjecté, ou que Windows s'arrête.
- **Verrouillé**, un volume montre son nom et sa taille ; l'ouvrir rend l'erreur 6002 et rien n'y est écrit. **Déverrouillé**, il se lit, s'écrit, se répare et s'optimise comme un autre.
- **Créer** un volume APFS chiffré : `format X: /fs:APFSCRYPT /q /v:Nom` en administrateur. Le mot de passe est demandé deux fois ; perdu, il ne se retrouve pas.
- **Chiffrer un volume APFS qui a déjà un contenu** : clic droit sur le lecteur, puis « Chiffrer... », ou `apfshfs-disk X: /ENCRYPT` en administrateur. Le mot de passe est demandé deux fois. Le volume reste utilisable pendant ce temps ; le débrancher ou arrêter Windows met seulement le travail en pause, et il reprend quand le volume est de nouveau déverrouillé. Jusqu'à la fin, macOS et les versions plus anciennes de ce driver refusent le volume sans rien y écrire ; ensuite, c'est un volume chiffré ordinaire, que macOS ouvre avec le mot de passe. Sur un disque à plusieurs volumes, un seul est chiffré à la fois (`apfshfs-disk X:\Nom /ENCRYPT`). Refusé si le volume a des instantanés. L'espace libre est aussi réécrit, pour que les fichiers supprimés ne restent pas lisibles ; un SSD peut toutefois garder d'anciennes copies hors de portée de tout logiciel.
- **APFS** : mot de passe seulement. Un volume dont la clé est liée à la puce d'un Mac ne peut pas être déverrouillé.
- **HFS+ sous CoreStorage** (disque externe chiffré par un ancien macOS) : se déverrouille, se lit, s'écrit et se répare ; ne se crée pas ici. Les structures de CoreStorage ne sont jamais modifiées. Un disque de démarrage chiffré, un disque Fusion, un groupe de plusieurs disques ou une conversion en cours restent fermés (erreur 50), sans que rien y soit écrit. Au-delà de 1 Tio, ou si la carte du volume ne peut pas être confirmée, le volume est en lecture seule.
- **VeraCrypt** : un volume APFS, HFS+ ou HFS dans un conteneur ou une partition déjà ouverts par VeraCrypt fonctionne comme sur un disque ordinaire, arrachage compris. VeraCrypt ne transmet pas TRIM pour un conteneur dans un fichier.
- **BitLocker** garde des zones pour lui dans chaque volume. Un volume formaté depuis VolFormat pendant que BitLocker le protège les évite : un fichier caché et verrouillé (`.bitlocker-reserve`) prend ces zones, et le volume est écrit, réparé, défragmenté et reçoit le TRIM comme un autre. Un volume APFS, HFS+ ou HFS copié là autrement (une image de disque, par exemple) n'a pas ce fichier : il est en lecture seule, et la réparation, la défragmentation et le TRIM sont refusés. Windows ne sait pas déchiffrer nos volumes sur place : pour retirer BitLocker, copier les fichiers ailleurs, puis formater. La commande `format` de Windows, elle, retire d'abord BitLocker.

Programmes : les demandes `FSCTL_HFSP_*` sont décrites dans `driver/demandes.h`.

## Compression
Les fichiers compressés par macOS se lisent tels quels. Depuis Windows, « Compresser le contenu pour minimiser l'espace disque nécessaire » (Propriétés, Avancé) et la commande
`compact` compressent les fichiers des volumes APFS et HFS+, au format de macOS : un Mac les lit sans aucun outil. « Décompresser » rend un fichier ordinaire.
- **Dossier marqué** : ses nouveaux fichiers sont compressés, et un nouveau dossier hérite de la marque. macOS ne connaît pas cette marque, il lit seulement les fichiers.
- **Un fichier compressé que l'on modifie** redevient ordinaire à la première écriture, puis est compressé de nouveau : tout de suite s'il est petit, sinon quelques secondes après sa fermeture. Modifier un gros fichier compressé prend donc d'abord toute sa taille sur le disque.
- **Une coupure de courant ou un disque débranché** laisse l'ancienne forme du fichier ou la nouvelle, avec le même contenu.
- **Réparation** : un fichier compressé abîmé devient un fichier ordinaire, qui garde chaque morceau encore lisible. Un morceau perdu (64 Ko) est remplacé par des zéros, et la réparation nomme le fichier.
- Ce que le format ne permet pas : HFS simple ; un fichier qui a une branche de ressources, là où macOS place le contenu compressé ; plus de 4 Go une fois compressé. Ces fichiers restent ordinaires. Un fichier qui n'y gagnerait rien est laissé tel quel.

## Entretien : apfshfs-disk.exe
`apfshfs-disk X:` choisit seul : TRIM sur un SSD, défragmentation sur un disque à plateaux. `/A` analyse, `/D` défragmente,
`/L` TRIM, `/C` vérifie sans rien écrire, `/F` répare, `/V` détaille, `/AUTO` traite tous nos volumes. Messages en français si Windows l'est, sinon en anglais.

Codes de retour, stables : 0 fait ou rien à faire ; 1 fait, anomalies toutes corrigées ou quelques fichiers en erreur ;
2 volume d'un autre format, rien d'écrit ; 3 pas fait ou pas terminé ; 4 une optimisation est déjà en cours sur ce disque
(0 avec `/AUTO`) ; 87 option inconnue. Une optimisation tient `Global\VolFormatOptimize-Disk<numéro>`, règle commune avec
les autres pilotes de VolFormat. Le `defrag.exe` de Windows ne la connaît pas et refuse nos volumes.

La tâche planifiée `\APFS-HFS+\Optimisation` lance `/AUTO` avec les réglages de celle de Windows (`ScheduledDefrag`), et ne
fait rien si celle-ci est désactivée : TRIM une fois par mois sur SSD, défragmentation à partir de 10 % sur disque à plateaux.
Clones, instantanés et liens restent intacts : un fichier qui partage ses blocs n'est pas déplacé.

## chkdsk
`uapfs.dll`, `uhfs+.dll` et `uhfs.dll` exportent `ChkdskEx`, chacune pour un seul format ; sur un autre volume elles
n'écrivent rien. `chkdsk` les atteint par le `uraw.dll` commun de VolFormat, installé par sa version 1.1 ou plus récente. `/f` répare, `/x` démonte d'abord.

### Fenêtre de réparation
Quand un volume est abîmé, Windows peut proposer « Analyser et réparer », puis « Réparer ce lecteur », comme pour ses propres formats. Il demande
l'état du volume au driver, puis charge « U » + le nom du système de fichiers + « .dll » depuis System32 : l'installateur y place donc les trois DLL.
Le driver écrit aussi l'évènement 55 dans le journal Système, une fois par montage. Même un volume trop abîmé pour être lu est annoncé ainsi : ses dossiers rendent une erreur, et la réparation reste possible.

Rien n'est annoncé, et la réparation refuse d'écrire, quand le volume utilise une fonction que ce driver ne connaît pas (chiffrement autre que par mot de passe, volume scellé, Fusion, journal externe, option inconnue), ou quand un ancien en-tête APFS, HFS+ ou HFS est resté sous autre chose : RAID ou LVM de Linux, LUKS, BitLocker, NTFS, FAT, exFAT, ReFS, ext, XFS, Btrfs, F2FS, ZFS, bcache, mémoire d'échange... Un tel reste n'est pas monté non plus. Seuls les signatures et les types de partition connus se reconnaissent ainsi : avant de réparer un disque que Windows dit abîmé, vérifiez que c'est encore un disque APFS ou HFS+.
VolFormat se servira de l'évènement pour poser la question quand Windows ne la
pose pas ; pas encore dans une version publiée.

L'installateur inscrit aussi `apfshfs-disk.exe` pour le futur `defrag.com` commun de VolFormat, en option (brouillon, pas encore publié).

## Installer
`setup/apfshfs.nsi` (NSIS) produit `ApfsHfs-setup.exe` (`/S` : silencieux ; anglais ou français). Il installe le pilote
puis, si VolFormat est absent ou plus ancien que la 1.1, lance `setup/volformat.ps1` : téléchargement de
`VolFormat-setup.exe` d'une version fixe publiée sur GitHub, comparaison avec l'empreinte SHA-256 inscrite dans
ce script (`$version`, `$attendu`), puis installation silencieuse. Les formats sont ajoutés à VolFormat seulement s'il est présent
à la fin. Sans connexion, ou si l'empreinte ne correspond pas, le pilote est installé seul. La désinstallation laisse VolFormat en place,
et le pilote disparaît au redémarrage suivant : d'ici là, l'installateur refuse de le réinstaller (code 5).
Le pilote démarre avec Windows, mais pas en mode sans échec : en cas de panne au démarrage, y désinstaller le pilote.

## Journal
Un volume HFS+ journalisé utilise le journal d'Apple. Les autres (HFS, HFS+ sans journal) reçoivent un journal à nous,
dans des blocs libres, décrit dans le dernier secteur du volume (`OHFPLOG1`) et retiré à l'éjection. Seul ce pilote sait
le relire : après un arrachage, rebrancher d'abord le disque ici.

APFS n'a pas de journal : chaque validation écrit un nouveau point de contrôle, l'ancien reste valable jusque-là.

## Limites
- Essayé seulement sous Windows Server 2022 et sur des images de disque : ni Windows 10 ou 11, ni vrai disque. macOS 15 et 26 relisent sans erreur les images écrites ici.
- APFS non pris en charge : volumes scellés (système de macOS) et disques Fusion. Rien n'y est écrit. Un conteneur à plusieurs volumes apparaît comme une seule lettre, un dossier par volume.
- Volume APFS avec instantanés : il s'écrit et se répare, et ce que gardent les instantanés n'est jamais modifié. Si la description
  des instantanés est elle-même abîmée, le volume est seulement contrôlé, pas réparé.
- Volume HFS+ mal démonté sans journal utilisable : lecture seule jusqu'à sa réparation (`apfshfs-disk X: /F`).
- Une enveloppe HFS qui contient un volume HFS+ : vérification seule.
- Un alias du Finder se suit comme un lien symbolique quand sa cible est dans le même volume, même déplacée ou renommée. Un alias vers
  un autre volume ou un serveur reste un fichier ordinaire : Windows ne peut pas savoir quel lecteur il désigne. Windows ne peut pas
  créer d'alias, et copier un alias avec l'Explorateur copie sa cible.
- `mklink /J` et `mklink /H` sont réservés à NTFS par `cmd.exe` ; PowerShell `New-Item` crée jonctions et liens physiques.
- L'installateur télécharge une seule version de VolFormat (1.1) : pour en changer, mettre à jour `$version` et `$attendu`.
- Compilé avec mingw-w64, pas avec le WDK de Microsoft ; signature de test uniquement.

## Auteurs du code repris
- Ernesto A. Fernández : le formatage APFS (`format/apfs/`, tiré de `mkapfs`, dans apfsprogs) et les tables Unicode d'APFS (tirées de linux-apfs-rw).
- Apple Inc. (LZFSE et LZVN) et Ernesto A. Fernández (LZBITMAP) : la décompression des fichiers compressés par macOS (`core/lzfse/`, tirée de linux-apfs-rw).
- Brad Boyer, Roman Zippel et les autres développeurs de `fs/hfsplus` dans Linux : les tables Unicode de HFS+.
- VolFormat contributors : trois fichiers qui relient le driver à VolFormat (`format/volformat/`).
- Matt Wu, Bo Brantén et les autres auteurs d'Ext4Fsd : la structure du driver suit la leur, sans code copié.

Mentions et licences exactes : [NOTICE.txt](NOTICE.txt).

## Contribuer
Ce projet est open source. Vous pouvez le reprendre, le modifier et le partager. Si possible, proposez vos changements ici,
par une issue ou une pull request, pour que tout le monde en profite.

Copyright (c) 2026 APFS & HFS+ for Windows contributors. Licence : GPL-2.0 seule ([LICENSE](LICENSE)). Les auteurs du code repris sont cités dans [NOTICE.txt](NOTICE.txt).

Projet indépendant, sans lien avec Apple Inc. ni approbation de sa part. Apple, Mac, macOS, Finder et FileVault sont des marques d'Apple Inc.

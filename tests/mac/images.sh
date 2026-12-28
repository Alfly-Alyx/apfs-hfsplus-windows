#!/bin/sh
# Sur un Mac jetable : cree de vraies images chiffrees par macOS, avec un mot de passe d'essai, et la liste de leur contenu.
# images.sh DOSSIER : chaque image sort en NOM.img.gz (octets bruts d'un disque GPT), avec NOM.txt (empreintes) et NOM.info.
set -x
O=$1; mkdir -p "$O"; W=$(mktemp -d); sw_vers > "$O/mac.info"; uname -m >> "$O/mac.info"
MDP='Essai 42 é'         # essai seulement
neuf() { rm -f "$W/$1.img"; dd if=/dev/zero of="$W/$1.img" bs=1m count=0 seek="$2" 2>/dev/null
         D=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$W/$1.img" | head -1 | awk '{print $1}'); }
contenu() { # DOSSIER GRAINE
  mkdir -p "$1/d/e é" "$1/lots"
  printf 'bonjour\n' > "$1/petit.txt"; : > "$1/vide"; cp /usr/share/dict/words "$1/mots.txt"
  openssl enc -aes-128-ctr -K "$(printf '%032d' "$2")" -iv 0 -in /dev/zero 2>/dev/null | head -c 3000001 > "$1/d/gros.bin"
  i=0; while [ $i -lt 300 ]; do printf 'fichier %d\n' $i > "$1/lots/f$i.txt"; i=$((i + 1)); done
  ln -s ../petit.txt "$1/d/lien"; ln "$1/petit.txt" "$1/d/dur.txt"; cp -c "$1/d/gros.bin" "$1/d/clone.bin"
  printf X | dd of="$1/d/clone.bin" bs=1 seek=500000 conv=notrunc 2>/dev/null
  ditto --hfsCompression "$1/mots.txt" "$1/d/compresse.txt"
  xattr -w essai.court "valeur" "$1/petit.txt"; xattr -wx essai.long "$(head -c 9000 /dev/zero | xxd -p | tr -d '\n' | tr 0 5)" "$1/petit.txt"
  mkfile -n 5m "$1/d/creux.bin" 2>/dev/null; printf fin | dd of="$1/d/creux.bin" bs=1 seek=4000000 conv=notrunc 2>/dev/null
  # Deux fichiers ecrits en alternance : plusieurs plages.
  i=0; while [ $i -lt 40 ]; do head -c 20000 "$1/mots.txt" >> "$1/d/a.bin"; tail -c 20000 "$1/mots.txt" >> "$1/d/b.bin"; sync; i=$((i + 1)); done
}
liste() { (cd "$1" && find . -type f ! -path './.fseventsd*' ! -path './.Spotlight*' ! -path './.Trashes*' -print0 | sort -z | xargs -0 shasum -a 256); }
sortir() { hdiutil detach "$D" -force || hdiutil detach "$D" -force; gzip -9c "$W/$1.img" > "$O/$1.img.gz"; ls -l "$O"; }

# 1. Volume chiffre des sa creation, a cote d'un volume en clair.
neuf chiffre 120
diskutil partitionDisk "$D" 1 GPT APFS Clair 0b
C=$(diskutil list "$D" | awk '/Apple_APFS/{print $NF}'); K=$(diskutil info -plist "$C" | plutil -extract APFSContainerReference raw - 2>/dev/null)
printf '%s' "$MDP" | diskutil apfs addVolume "$K" APFS Secret -stdinpassphrase -passphraseHint "indice d essai"
contenu /Volumes/Clair 1; contenu /Volumes/Secret 2; sync
liste /Volumes/Clair > "$O/chiffre-clair.txt"; liste /Volumes/Secret > "$O/chiffre-secret.txt"
diskutil apfs list > "$O/chiffre.info"; diskutil apfs listCryptoUsers "${K}s2" >> "$O/chiffre.info"
diskutil unmountDisk force "$K"; fsck_apfs -n "/dev/r$K" >> "$O/chiffre.info" 2>&1; sortir chiffre

# 2. Volume seul, sensible a la casse, chiffre apres coup : les fichiers d'avant sont convertis.
neuf converti 120
diskutil partitionDisk "$D" 1 GPT 'Case-sensitive APFS' Avant 0b
C=$(diskutil list "$D" | awk '/Apple_APFS/{print $NF}'); K=$(diskutil info -plist "$C" | plutil -extract APFSContainerReference raw - 2>/dev/null)
contenu /Volumes/Avant 3; sync
printf '%s' "$MDP" | diskutil apfs encryptVolume "${K}s1" -user disk -stdinpassphrase
i=0; while [ $i -lt 40 ] && diskutil apfs list "$K" | grep -q 'Encryption Progress\|Conversion Progress'; do sleep 2; i=$((i + 1)); done
liste /Volumes/Avant > "$O/converti.txt"; diskutil apfs list "$K" > "$O/converti.info"; diskutil unmountDisk force "$K"; sortir converti

# 3. Avec un instantane.
neuf instantane 120
diskutil partitionDisk "$D" 1 GPT APFS Rien 0b
C=$(diskutil list "$D" | awk '/Apple_APFS/{print $NF}'); K=$(diskutil info -plist "$C" | plutil -extract APFSContainerReference raw - 2>/dev/null)
diskutil apfs deleteVolume "${K}s1"; printf '%s' "$MDP" | diskutil apfs addVolume "$K" APFS Fige -stdinpassphrase
contenu /Volumes/Fige 4; sync; tmutil localsnapshot /Volumes/Fige; printf 'apres\n' > /Volumes/Fige/petit.txt; rm /Volumes/Fige/lots/f7.txt; sync
liste /Volumes/Fige > "$O/instantane.txt"; diskutil apfs listSnapshots /Volumes/Fige > "$O/instantane.info" 2>&1; diskutil unmountDisk force "$K"; sortir instantane

# 4. HFS+ sous Core Storage : ce Mac sait-il encore en creer ?
neuf corestorage 400
{ diskutil partitionDisk "$D" 1 GPT JHFS+ Vieux 0b; P=$(diskutil list "$D" | awk '/Apple_HFS/{print $NF}')
  printf '%s' "$MDP" | diskutil coreStorage convert "$P" -stdinpassphrase; diskutil coreStorage list; } > "$O/corestorage.info" 2>&1
hdiutil detach "$D" -force; cat "$O"/*.info

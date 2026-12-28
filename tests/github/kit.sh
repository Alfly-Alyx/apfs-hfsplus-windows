#!/bin/sh
# Prepare le kit d'essai Windows : kit.sh DOSSIER, qui contient deja disque.tgz et abime.tgz.
# L'installateur porte la version a distribuer ; ESSAI=1 y met le pilote avec traces. apfshfs-disk.exe, a part, a les reglages d'essai.
# La cle de signature est jetable : elle est effacee a la fin.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); K=$(cd "$1" && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
OUT="$W/a" ESSAI=1 sh "$R/build.sh" >/dev/null
if [ "$ESSAI" ]; then B="$W/a"; else B="$W/b"; OUT="$B" sh "$R/build.sh" >/dev/null; fi
openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 365 -subj "/CN=ApfsHfs essai" \
  -addext "extendedKeyUsage=codeSigning" -keyout "$W/k.pem" -out "$W/c.pem" 2>/dev/null
mkdir "$W/e"; cp "$B/apfshfs-format.dll" "$B/apfshfs-menu.dll" "$B/apfshfs-disk.exe" "$B"/u*.dll "$W/e/"
osslsigncode sign -h sha256 -ph -certs "$W/c.pem" -key "$W/k.pem" -n "APFS & HFS+ for Windows (essai)" -in "$B/apfshfsd.sys" -out "$W/e/apfshfsd.sys" >/dev/null
makensis -V2 -DENTREE="$W/e" -DSORTIE="$K/ApfsHfs-setup.exe" "$R/setup/apfshfs.nsi"
openssl x509 -in "$W/c.pem" -outform der -out "$K/essai.cer"
cp "$R"/tests/github/*.ps1 "$R/setup/optimisation.ps1" "$R/setup/volformat.ps1" "$W/a/apfshfs-disk.exe" "$K/"

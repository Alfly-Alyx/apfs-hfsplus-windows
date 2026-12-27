#!/bin/sh
# Paquet d'essai pour une machine virtuelle Windows 10 ou 11 : paquet.sh DOSSIER_DU_KIT FICHIER.zip
# Le kit est pris tel quel, fait par tests/github/kit.sh ou lancer.sh : donc celui qui vient d'etre essaye. A ne pas publier.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); K=$(cd "$1" && pwd); Z=$(realpath -m "$2"); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
D="$W/ApfsHfs-essai-VM"; mkdir "$D"
rm -f "$K/uraw.dll" "$K/ancien.exe"         # essais reserves a GitHub
cp "$K"/* "$R"/tests/vm/*.cmd "$R/tests/vm/README.txt" "$D/"
rm -f "$Z"; cd "$W"; zip -qr "$Z" "$(basename "$D")"

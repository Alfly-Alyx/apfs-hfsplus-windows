#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Disque d'essai de volumes a laisser tranquilles : etrangers.sh HFSPLUS-ILLISIBLE.img HFS-ILLISIBLE.img APFS-ILLISIBLE.img APFS.img JOURNAL.img SORTIE.tgz
# Les trois premieres viennent de alertes.py, les deux autres sont saines ; JOURNAL.img : HFS+ journalise.
# etrangers.txt : un volume par ligne, ce que Windows doit en voir (RAW, ou le systeme de fichiers), et l'empreinte de ses octets.
set -e
T=$(cd "$(dirname "$0")" && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
set -- "$(realpath "$1")" "$(realpath "$2")" "$(realpath "$3")" "$(realpath "$4")" "$(realpath "$5")" "$(realpath -m "$6")"
cd "$W"; : > etrangers.txt; L=
faire() { # NUMERO IMAGE CAS TYPE ATTENDU
  if [ "$3" = tel-quel ]; then cp "$2" "$3.img"; else python3 "$T/etrangers.py" "$2" . "$3" >/dev/null; fi
  mv "$3.img" "$1.img"; echo "$3-$1 $5 $(sha256sum < "$1.img" | cut -d' ' -f1)" >> etrangers.txt; L="$L $4$1.img"
}
faire 1 "$1" md12 '' RAW
faire 2 "$2" md10 '' RAW
faire 3 "$3" md12 '' RAW
faire 4 "$3" lvm '' RAW
faire 5 "$1" md090 '' RAW
faire 6 "$4" md12 '' RAW
faire 7 "$1" tel-quel raid: RAW
faire 8 "$4" fusion '' RAW
faire 9 "$4" chiffre-vieux '' APFS
faire 10 "$5" journal-dehors '' HFS+
python3 "$T/disque.py" etrangers.vhdx $L
tar -czf "$6" etrangers.vhdx etrangers.txt; cat etrangers.txt; ls -l "$6"

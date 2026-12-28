#!/bin/sh
# Disques d'essai de stockage.ps1 : stockage.sh MAC.img SORTIE.tgz
# MAC.img : partition CoreStorage chiffree par macOS, mot de passe fvde-TEST (test_data/fvdetest.qcow2 de log2timeline/dfvfs).
# Les outils d'essai viennent de $OUTILS (stockage, formater_image, ecrire_image, lire_image, verifier_image).
set -e
T=$(cd "$(dirname "$0")/.." && pwd); S=$(realpath -m "$2"); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
cp --sparse=always "$1" "$W/p.img"; cd "$W"; M='Essai 42 é'; export ASAN_OPTIONS=detect_leaks=0 NEUF=1
liste() { "$OUTILS/lire_image" -s ${3:+-p "$3"} "$2.img" 2>/dev/null | grep -v '  \./\.journal' > "$1.txt"; }
truncate -s 300M q.hfs; "$OUTILS/formater_image" hfs+ q.hfs 512 4096 j Coffre; GATHER=1 "$OUTILS/ecrire_image" q.hfs 77 1500 0; "$OUTILS/stockage" -c q.hfs q.img "$M" 23
truncate -s 40M s.hfs; "$OUTILS/formater_image" hfs+ s.hfs 512 4096 j Essai; "$OUTILS/ecrire_image" s.hfs 31 3000 0; python3 "$T/abimer.py" s.hfs s1.hfs "${GRAINE:-8}" 4
"$OUTILS/stockage" -c s1.hfs s.img mdp 3; "$OUTILS/verifier_image" s1.hfs r | tail -1; mv s1.hfs.rep t.img
truncate -s 20M v.hfs; "$OUTILS/formater_image" hfs+ v.hfs 512 4096 j Essai; "$OUTILS/ecrire_image" v.hfs 9 200 0
"$OUTILS/stockage" -c v.hfs t1.img mdp 2 demarrage; "$OUTILS/stockage" -c v.hfs t2.img mdp 2 fusion; "$OUTILS/stockage" -c v.hfs u.img '' 4
liste p p fvde-TEST; liste q q "$M"; liste s t; liste u u; wc -l ?.txt
for i in p q s t1 t2; do echo "$i $(sha256sum < $i.img | cut -d' ' -f1)"; done > sommes.txt
python3 "$T/disque.py" stockage.vhdx cs:p.img cs:q.img cs:s.img cs:t1.img cs:t2.img cs:u.img
tar -czf "$S" stockage.vhdx p.txt q.txt s.txt u.txt sommes.txt; ls -l "$S"

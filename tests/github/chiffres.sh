#!/bin/sh
# Disques d'essai de chiffres.ps1 : chiffres.sh MAC.img SORTIE.tgz
# MAC.img : partition d'un volume chiffre par macOS, mot de passe apfs-TEST (test_data/apfs_encrypted.dmg de log2timeline/dfvfs).
# Les outils d'essai et mkapfs viennent de $OUTILS (chiffrer, ecrire_image, lire_image, deux_volumes, verifier_apfs, mkapfs).
set -e
T=$(cd "$(dirname "$0")/.." && pwd); S=$(realpath -m "$2"); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
cp "$1" "$W/p.img"; cd "$W"; M='Essai 42 é'; export ASAN_OPTIONS=detect_leaks=0
liste() { "$OUTILS/lire_image" -s -p "$2" "$1.img" 2>/dev/null > "$1.txt"; }
truncate -s 400M q.img; "$OUTILS/mkapfs" -L Chiffre q.img; "$OUTILS/chiffrer" q.img "$M" 1 'indice é'; MDP=$M "$OUTILS/ecrire_image" q.img 77 1500 0
truncate -s 60M r.img; "$OUTILS/mkapfs" -L Clair r.img; "$OUTILS/deux_volumes" r.img Secret
VOLUME=1 "$OUTILS/ecrire_image" r.img 5 400 0; VOLUME=2 "$OUTILS/ecrire_image" r.img 6 400 0; "$OUTILS/chiffrer" r.img "$M" 2
truncate -s 60M s0.img; "$OUTILS/mkapfs" -L Essai s0.img; "$OUTILS/chiffrer" s0.img mdp; MDP=mdp "$OUTILS/ecrire_image" s0.img 31 6000 0
"$OUTILS/chiffrer" -v s0.img mdp; python3 "$T/abimer_apfs.py" s0.img s.img 403 6; mv s0.img.blocs s.img.blocs; "$OUTILS/chiffrer" -r s.img mdp
cp s.img t.img; CLE=mdp "$OUTILS/verifier_apfs" t.img r | tail -1; mv t.img.rep t.img
liste p apfs-TEST; liste q "$M"; liste r "$M"; liste t mdp; mv t.txt s.txt; wc -l ?.txt
for i in p q r s; do echo "$i $(sha256sum < $i.img | cut -d' ' -f1)"; done > sommes.txt
python3 "$T/disque.py" chiffres.vhdx p.img r.img s.img; python3 "$T/disque.py" gros.vhdx q.img
tar -czf "$S" chiffres.vhdx gros.vhdx p.txt q.txt r.txt s.txt sommes.txt; ls -l "$S"

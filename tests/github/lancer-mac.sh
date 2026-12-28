#!/bin/sh
# Lance tests/mac/images.sh sur une machine macOS de GitHub, par la branche "essais" : meme principe que lancer.sh.
# lancer-mac.sh DOSSIER : y fait relire par macOS les images de ce dossier (tests/mac/relire.sh), au lieu d'en creer.
# Les images reviennent dans le journal, entre <<<RETOUR et RETOUR>>>.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
U=$(git -C "$R" remote get-url origin); N=$(git -C "$R" config user.name); M=$(git -C "$R" config user.email)
mkdir -p "$W/b/.github/workflows"; if [ "$1" ]; then cp -r "$1" "$W/b/kit"; cp "$R/tests/mac/relire.sh" "$W/b/"; else cp "$R/tests/mac/images.sh" "$W/b/"; fi; cp "$R/tests/github/macos.yml" "$W/b/.github/workflows/"
cd "$W/b"; git init -q -b essais; git add -A
git -c user.name="$N" -c user.email="$M" commit -qm "Images d'essai macOS de $(git -C "$R" rev-parse --short HEAD)"
git push -qf "$U" essais

#!/bin/sh
# Lance l'essai sur une machine windows-2022 de GitHub : lancer.sh DOSSIER_DU_KIT
# Le kit est fabrique ici et pousse seul dans la branche "essais" : une seule machine, peu de minutes,
# et rien dans le stockage d'artefacts de GitHub.
# VOLFORMAT=sources de VolFormat : essaie aussi le vrai chkdsk avec son module.
# Dans un depot public, le kit est visible par tous : n'y mettre que ce qui peut l'etre.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); K=$(cd "$1" && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
sh "$R/tests/github/kit.sh" "$K"
# Essai seulement : le module de chkdsk, compile depuis les sources de VolFormat. Jamais dans l'installateur.
rm -f "$K/uraw.dll"
if [ "$VOLFORMAT" ]; then
  x86_64-w64-mingw32-gcc -shared -O2 -s -static -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -o "$K/uraw.dll" \
    "$VOLFORMAT/chkdsk/uraw.c" "$VOLFORMAT/chkdsk/signature.c" "$VOLFORMAT/chkdsk/uraw.def"
fi
# REPARATION=commit de VolFormat : la machine d'essai compile sa question de reparation et l'essaie. Rien de lui n'est dans le kit.
rm -f "$K/volformat.txt"; if [ "$REPARATION" ]; then echo "$REPARATION" > "$K/volformat.txt"; fi
# SCRIPT="chiffres.ps1 stockage.ps1 veracrypt.ps1 essai.ps1" : ces essais, chacun sur sa machine, au lieu d'essai.ps1 seul. Chacun a
# ses disques dans le kit : chiffres.tgz (chiffres.sh), stockage.tgz (stockage.sh), veracrypt.tgz. menu.ps1 et arrachage.ps1 n'en ont pas.
# SANS="formatage fenetre" : saute des parties deja reussies avec le meme driver, pour ne refaire que le reste.
rm -f "$K/sans.txt"; if [ "$SANS" ]; then echo "$SANS" > "$K/sans.txt"; fi
# Essai seulement : installateur d'avant le changement de nom (ANCIEN=fichier), dont le nouveau doit retirer le pilote. Son
# pilote n'est pas signe, donc pas charge : le cas d'un ancien pilote en service demande un redemarrage, que cet essai n'a pas.
rm -f "$K/ancien.exe"; if [ "$ANCIEN" ]; then cp "$ANCIEN" "$K/ancien.exe"; fi
U=$(git -C "$R" remote get-url origin); N=$(git -C "$R" config user.name); M=$(git -C "$R" config user.email)
mkdir -p "$W/b/.github/workflows"; cp -r "$K" "$W/b/kit"
sed "s/essai: \[.*/essai: [$(echo ${SCRIPT:-essai.ps1} | tr ' ' ',')]/" "$R/tests/github/windows.yml" > "$W/b/.github/workflows/windows.yml"
cd "$W/b"; git init -q -b essais; git add -A
git -c user.name="$N" -c user.email="$M" commit -qm "Kit d'essai Windows de $(git -C "$R" rev-parse --short HEAD)"
git push -qf "$U" essais

#!/bin/sh
# Sur un Mac jetable : ce que notre moteur ou le driver a ecrit est-il sain et exact pour macOS ?
# relire.sh DOSSIER : NOM.img.gz (disque GPT brut), NOM.txt (empreintes attendues), NOM.mdp (mot de passe d'essai, s'il y en a un).
# NOM.refuse : volume a moitie chiffre par nous ; macOS doit le refuser, sans rien y ecrire.
MDP=; rate=0
dit() { echo "MAC $*"; }
for g in "$1"/*.img.gz; do
  n=$(basename "$g" .img.gz); i="$1/$n.img"; gunzip -c "$g" > "$i"
  D=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$i" | head -1 | awk '{print $1}')
  sleep 2; C=$(diskutil list "$D" | awk '/Apple_APFS/{print $NF}'); m="/tmp/m.$n"; mkdir -p "$m"
  if [ -f "$1/$n.refuse" ]; then
    K=$(diskutil info -plist "$C" | plutil -extract APFSContainerReference raw - 2>/dev/null); a=$(shasum -a 256 < "/dev/r${C}"); diskutil apfs list | grep -v '^$'
    diskutil apfs unlockVolume "${K}s1" -stdinpassphrase < "$1/$n.mdp"; diskutil mount "${K}s1"; mount_apfs "/dev/${K}s1" "$m"; e=$?; mount | grep "$K"
    fsck_apfs -n "/dev/r$K" 2>&1 | tail -20; b=$(shasum -a 256 < "/dev/r${C}")
    if [ $e != 0 ] && ! mount | grep -q "$K"; then dit "$n OK refuse"; else dit "$n ECHEC monte"; rate=1; fi
    if [ "$a" = "$b" ]; then dit "$n OK rien d'ecrit"; else dit "$n ECHEC volume change"; rate=1; fi
    hdiutil detach "$D" -force >/dev/null; rm -f "$i"; continue
  fi
  if [ "$C" ]; then
    K=$(diskutil info -plist "$C" | plutil -extract APFSContainerReference raw - 2>/dev/null); V=${K}s${VOL:-1}
    [ -f "$1/$n.vol" ] && V=${K}s$(cat "$1/$n.vol")
    if [ -f "$1/$n.mdp" ]; then
      diskutil apfs unlockVolume "$V" -nomount -stdinpassphrase < "$1/$n.mdp" || { dit "$n ECHEC deverrouillage"; rate=1; }
    fi
    diskutil unmountDisk force "$K" >/dev/null 2>&1; fsck_apfs -n "/dev/r$K" > /tmp/f 2>&1; r=$?
    mount_apfs -o rdonly "/dev/$V" "$m" || { dit "$n ECHEC montage"; rate=1; }
  elif diskutil list "$D" | grep -q Apple_CoreStorage; then
    U=$(diskutil cs list | awk '/Logical Volume [0-9A-F]/{print $NF}' | tail -1); [ "$U" ] || { dit "$n ECHEC pas de volume logique"; rate=1; }
    [ -f "$1/$n.mdp" ] && { diskutil cs unlockVolume "$U" -stdinpassphrase < "$1/$n.mdp" || { dit "$n ECHEC deverrouillage"; rate=1; }; }
    V=$(diskutil cs info "$U" | awk '/Device Identifier/{print $NF}'); [ "$V" ] || diskutil cs list
    diskutil unmount force "$V" >/dev/null 2>&1; fsck_hfs -fn "/dev/r$V" > /tmp/f 2>&1; r=$?
    mount_hfs -o rdonly "/dev/$V" "$m" || { dit "$n ECHEC montage"; rate=1; }
  else
    V=$(diskutil list "$D" | awk '/Apple_HFS/{print $NF}'); diskutil unmountDisk force "$D" >/dev/null 2>&1
    fsck_hfs -fn "/dev/r$V" > /tmp/f 2>&1; r=$?
    mount_hfs -o rdonly "/dev/$V" "$m" || { dit "$n ECHEC montage"; rate=1; }
  fi
  v=XX; [ -f "$1/$n.vol" ] && v='crypto I/O failed/was skipped'               # l'autre volume du disque, reste verrouille
  grep -v "is greater than current time\|$v" /tmp/f > /tmp/g; mv /tmp/g /tmp/f       # nos images portent une date fixe, parfois a venir
  if [ $r = 0 ] && ! grep -i 'error\|warning\|invalid\|incorrect\|corrupt' /tmp/f; then dit "$n OK fsck"; else dit "$n ECHEC fsck $r"; rate=1; cat /tmp/f; fi
  (cd "$m" && find . -type f ! -path './.fseventsd*' ! -path './.Spotlight*' ! -path './.Trashes*' ! -path './.journal*' ! -path './*HFS+ Private*' -print0 | xargs -0 shasum -a 256) > /tmp/vu 2>/tmp/e
  # Les noms : HFS+ les rend decomposes, notre liste les a composes. On compare donc les noms sous une seule forme.
  python3 - "$1/$n.txt" /tmp/vu "$n" <<'P' || rate=1
import sys, unicodedata
f = lambda p: sorted(unicodedata.normalize("NFD", l) for l in open(p, encoding="utf-8", errors="surrogateescape").read().split("\n") if l)
a, b = f(sys.argv[1]), f(sys.argv[2])
manque, trop = [x for x in a if x not in set(b)], [x for x in b if x not in set(a)]
print("MAC", sys.argv[3], "OK" if not manque and not trop else "ECHEC", "contenu", len(a), "fichiers, manquants", len(manque), "en trop", len(trop))
for x in manque[:5] + ["---"] + trop[:5]: print("   ", ascii(x))
sys.exit(1 if manque or trop else 0)
P
  head -3 /tmp/e; umount "$m" 2>/dev/null || diskutil unmount force "$m"; hdiutil detach "$D" -force >/dev/null || hdiutil detach "$D" -force; rm -f "$i"
done
dit "FIN $rate"; exit $rate

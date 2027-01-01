#!/bin/bash
# preparer.sh KIT lot : un seul demarrage de base ; puis, pour chaque cas, preparer.sh KIT cas NOM repart de ce disque. Une etape par cas : GitHub montre chaque resultat tout de suite.
# preparer.sh KIT FORMAT, ou KIT SCRIPT.ps1, ou KIT echange (disque remplace par un autre) : machine virtuelle Windows Server 2022 (disque d'evaluation de Microsoft) avec le kit, puis rempli.py. Sur une machine jetable, en root.
set -e; K=$(cd "$1" && pwd); W=/mnt/w; mkdir -p $W; chmod a+rw /dev/kvm; export DEBIAN_FRONTEND=noninteractive
if [ "$2" = cas ]; then
  [ -e $W/pret ] || { echo "ECHEC : pas de machine de base"; exit 1; }
  rm -f $W/cas.qcow2; qemu-img create -q -f qcow2 -b $W/win.raw -F raw $W/cas.qcow2; [ ! -e $W/v.fd ] || cp -n $W/v.fd $W/v0.fd; [ ! -e $W/v0.fd ] || cp $W/v0.fd $W/v.fd
  export RESEAU=user,restrict=on,model=e1000e DISQUE=format=qcow2,file=$W/cas.qcow2; R=0
  case $3 in echange) python3 -u $K/vm/echange.py || R=1;; *) python3 -u $K/vm/rempli.py $3 || R=1;; esac
  pkill -9 qemu-system || true; exit $R
fi
apt-get update >/dev/null; apt-get install -y qemu-system-x86 qemu-utils ntfs-3g ovmf imagemagick >/dev/null
curl -sSL --retry 3 -o $W/win.vhd 'https://go.microsoft.com/fwlink/p/?linkid=2195166&clcid=0x409&culture=en-us&country=us'
F=$(qemu-img info $W/win.vhd | sed -n 's/^file format: //p'); if [ "$F" = raw ]; then F=vpc; fi
qemu-img convert -f $F -O raw $W/win.vhd $W/win.raw; rm $W/win.vhd
L=$(losetup -fP --show $W/win.raw); P=$(lsblk -bnro NAME,SIZE ${L}p* | sort -k2 -n | tail -1 | cut -d' ' -f1)
mkdir -p $W/m; ntfs-3g -o remove_hiberfile /dev/$P $W/m
cp -r $K $W/m/kit; rm -f $W/m/kit/script.txt; mkdir -p $W/m/Windows/Panther; cp $K/vm/unattend.xml $W/m/Windows/Panther/
if [ -d $W/m/Windows/System32/Sysprep ]; then cp $K/vm/unattend.xml $W/m/Windows/System32/Sysprep/; fi
case "$2" in *.ps1|lot)        # la machine virtuelle n'a pas de reseau
  echo "$2" > $W/m/kit/script.txt; curl -sSL --retry 3 -o $W/m/kit/VolFormat-setup.exe "$(grep -o "https://github.com/[^']*VolFormat-setup.exe" $K/poser.ps1)";;
  echange) echo "$2" > $W/m/kit/script.txt;;
esac
umount $W/m; losetup -d $L; sync
if fdisk -l $W/win.raw | grep -q "type: gpt"; then cp /usr/share/OVMF/OVMF_VARS_4M.fd $W/v.fd; fi
if [ "$2" = lot ]; then export RESEAU=user,restrict=on,model=e1000e; python3 -u $K/vm/rempli.py base; touch $W/pret; exit 0; fi     # un reseau sans sortie : \\localhost repond
if [ "$2" = echange ]; then exec python3 -u $K/vm/echange.py; fi
exec python3 -u $K/vm/rempli.py "$2"

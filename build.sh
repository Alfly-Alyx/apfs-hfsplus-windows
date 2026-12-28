#!/bin/sh
# Compile apfshfsd.sys (x64) avec clang, l'editeur de liens de les en-tetes mingw-w64.
set -e
cd "$(dirname "$0")"
O=${OUT:-build}; mkdir -p "$O"
CF="-target x86_64-w64-mingw32 -std=gnu11 -O2 -g0 -fms-extensions -ffreestanding -fasynchronous-unwind-tables -fgnu89-inline -mno-red-zone \
 -mno-stack-arg-probe -mno-mmx -mno-sse -mno-avx -fno-stack-protector \
 -D_WIN64 -D_AMD64_ -DNTDDI_VERSION=0x0A000000 -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 ${DBG:+-DDBG=1} ${ESSAI:+-DHFSP_ESSAI=1} \
 -isystem /usr/x86_64-w64-mingw32/include -isystem /usr/x86_64-w64-mingw32/include/ddk \
 -Wall -Wextra -Wframe-larger-than=1024"
for f in core/recognize core/hfsp core/hfsp_log core/hfsp_write core/hfsp_tables core/apfs core/crypt core/cs core/apfs_crypt core/apfs_tables core/apfs_tree core/apfs_tx core/apfs_write core/apfs_newkey core/alias core/pack core/deflate core/lzfse/lzfse_decode_base core/lzfse/lzfse_fse core/lzfse/lzvn_decode_base core/lzfse/libzbitmap core/fs driver/init driver/disk driver/mount driver/create driver/read driver/info driver/dir driver/write driver/press driver/change driver/link driver/letter driver/convert; do
  rm -f "$O/$(basename $f).o"
  # Le decodeur LZFSE garde un en-tete de 770 octets sur la pile ; il n'appelle rien.
  clang $CF $(case $f in */lzfse_decode_base) echo -Wframe-larger-than=1100;; esac) -c "$f.c" -o "$O/$(basename $f).o" &
done
wait    # une compilation ratee laisse un .o manquant : l'edition de liens echoue
# L'editeur de liens de GNU : Windows refuse de charger (erreur 487) les pilotes que produit ld.lld.
x86_64-w64-mingw32-ld --subsystem native:10.0 --major-os-version 10 --minor-os-version 0 -e DriverEntry --image-base 0x140000000 \
  --dynamicbase --nxcompat --no-insert-timestamp --allow-multiple-definition -s -o "$O/apfshfsd.sys" "$O"/recognize.o "$O"/hfsp.o "$O"/hfsp_log.o "$O"/hfsp_write.o "$O"/hfsp_tables.o "$O"/apfs.o "$O"/crypt.o "$O"/cs.o "$O"/apfs_crypt.o "$O"/apfs_tables.o "$O"/apfs_tree.o "$O"/apfs_tx.o "$O"/apfs_write.o "$O"/apfs_newkey.o "$O"/alias.o "$O"/pack.o "$O"/deflate.o "$O"/lzfse_decode_base.o "$O"/lzfse_fse.o "$O"/lzvn_decode_base.o "$O"/libzbitmap.o "$O"/fs.o "$O"/init.o "$O"/disk.o "$O"/mount.o \
  "$O"/create.o "$O"/read.o "$O"/info.o "$O"/dir.o "$O"/write.o "$O"/press.o "$O"/change.o "$O"/link.o "$O"/letter.o "$O"/convert.o -L/usr/x86_64-w64-mingw32/lib -lntoskrnl -lhal
ls -l "$O/apfshfsd.sys"
# Tous les moteurs, pour les programmes qui montent un volume eux-memes.
FS="core/recognize.c core/hfsp.c core/hfsp_log.c core/hfsp_write.c core/hfsp_tables.c core/apfs.c core/crypt.c core/cs.c core/apfs_crypt.c core/apfs_tables.c \
 core/apfs_tree.c core/apfs_tx.c core/apfs_write.c core/apfs_newkey.c core/alias.c core/pack.c core/deflate.c core/lzfse/lzfse_decode_base.c core/lzfse/lzfse_fse.c core/lzfse/lzvn_decode_base.c core/lzfse/libzbitmap.c core/fs.c"
# Bibliotheque de formatage pour VolFormat.
x86_64-w64-mingw32-gcc -shared -O2 -s -static -Wall -fno-strict-aliasing -Wno-address-of-packed-member \
  -mno-ms-bitfields -D__USE_MINGW_ANSI_STDIO=1 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -Iformat/apfs -o "$O/apfshfs-format.dll" \
  format/apfshfs-format.c format/apfshfs-format.def outils/bitlocker.c format/volformat/volume.c format/apfs/*.c \
  core/hfsp_format.c $FS -ladvapi32 -lntdll
ls -l "$O/apfshfs-format.dll"
# format X: /fs:APFSCRYPT : volume APFS a mot de passe.
x86_64-w64-mingw32-gcc -shared -O2 -s -static -Wall -Wextra -Wno-sign-compare -Wno-unused-parameter -fno-strict-aliasing -Wno-address-of-packed-member \
  -mno-ms-bitfields -D__USE_MINGW_ANSI_STDIO=1 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DMOT_DE_PASSE -Iformat/apfs -Icore -o "$O/uapfscrypt.dll" \
  format/commande.c format/commande.def format/apfshfs-format.c format/volformat/volume.c format/apfs/*.c outils/console.c outils/motdepasse.c outils/textes.c outils/bitlocker.c \
  core/hfsp_format.c $FS -ladvapi32 -lntdll -lcredui -lole32
ls -l "$O/uapfscrypt.dll"
# Clic droit d'un lecteur : deverrouiller, verrouiller, chiffrer.
x86_64-w64-mingw32-gcc -shared -O2 -s -static -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -o "$O/apfshfs-menu.dll" \
  outils/menu.c outils/menu.def outils/motdepasse.c outils/textes.c -lshell32 -lole32 -luuid -lcredui
ls -l "$O/apfshfs-menu.dll"
# Entretien des volumes : defragmentation, TRIM, verification.
x86_64-w64-mingw32-gcc -municode -D__USE_MINGW_ANSI_STDIO=1 -O2 -s -static -Wall -Wextra -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 ${ESSAI:+-DHFSP_ESSAI} -Icore -o "$O/apfshfs-disk.exe" outils/apfshfs-disk.c outils/verifier.c outils/motdepasse.c outils/bitlocker.c outils/textes.c \
  core/hfsp_check.c core/apfs_check.c core/pack_check.c $FS -ladvapi32 -lole32 -loleaut32 -ltaskschd -luuid -lcredui -lbcrypt
ls -l "$O/apfshfs-disk.exe"
# chkdsk : une DLL par format, appelee par le module commun de VolFormat.
for d in "uapfs APFS" "uhfs+ HFSPLUS" "uhfs HFS"; do
  set -- $d
  x86_64-w64-mingw32-gcc -shared -D__USE_MINGW_ANSI_STDIO=1 -O2 -s -static -Wall -Wextra -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DFORMAT=VERIFY_$2 \
    -Icore -o "$O/$1.dll" outils/chkdsk.c outils/chkdsk.def outils/console.c outils/verifier.c outils/motdepasse.c outils/bitlocker.c outils/textes.c \
    core/hfsp_check.c core/apfs_check.c core/pack_check.c $FS -lcredui -lole32 &
done
wait
ls -l "$O"/u*.dll

#!/usr/bin/env python3
"""echange.py : un disque amovible est remplace par un autre, du meme format, pendant que quatre fils ecrivent sur le premier par des acces deja
ouverts (essai imagine par le projet XFS for Windows). Rien du premier ne doit arriver sur le second. Deux facons : avec une seconde sans disque,
comme un vrai lecteur de cartes, et immediate, possible seulement avec un lecteur emule ; NTFS sert de repere. Une fois par format, le second
disque est aussi insere seul, pour savoir ce que son montage change."""
import base64, os, queue, random, re, shutil, socket, struct, subprocess, sys, threading, time
W = '/mnt/w'; MO = 1 << 20; TAILLE = 200 * MO; T0 = time.time(); rate = 0; random.seed(7)
def note(*a): print('%4ds' % (time.time() - T0), *a, flush=True)
def voir(quoi, ok, r=''):
    global rate; note(('OK    ' if ok else 'ECHEC ') + quoi, r); rate += not ok
def vierge(f, signature):       # une partition a 1 Mio
    with open(f, 'wb') as x:
        x.truncate(TAILLE); x.seek(440); x.write(struct.pack('<I', signature)); x.seek(446)
        x.write(struct.pack('<B3sB3sII', 0, b'\xfe\xff\xff', 7, b'\xfe\xff\xff', 2048, TAILLE // 512 - 2048)); x.seek(510); x.write(b'\x55\xaa')
def copie(a, b): shutil.copyfile(W + '/' + a, W + '/' + b)
MARQUES = [m.encode(c) for m in ('ECHANGE-A',) for c in ('ascii', 'utf-16le', 'utf-16be')]
def comparer(a, b):             # secteurs changes, secteurs du premier disque, premiers numeros
    with open(W + '/' + a, 'rb') as x, open(W + '/' + b, 'rb') as y: p, q = x.read(), y.read()
    c = [i for i in range(0, TAILLE, 512) if p[i:i + 512] != q[i:i + 512]] if p != q else []; e = [i for i in c if any(m in q[i:i + 512] for m in MARQUES)]
    return len(c), len(e), ' '.join(str(i // 512) for i in c[:12])
# ---- machine
for f in 'vide', 'a', 'b', 'ma', 'mb': vierge('%s/%s.raw' % (W, f), 0xA11A0000 + ord(f[-1]))
c = ['qemu-system-x86_64', '-enable-kvm', '-machine', 'pc', '-smbios', 'type=1,manufacturer=QEMU,product=QEMU', '-cpu', 'host,pmu=off', '-smp', '4', '-m', '6G', '-drive', 'if=ide,index=0,format=raw,file=%s/win.raw,cache=unsafe' % W,
     '-device', 'qemu-xhci,id=xhci', '-drive', 'if=none,id=cle,format=raw,file=%s/vide.raw,cache=writeback' % W, '-device', 'usb-storage,bus=xhci.0,drive=cle,id=u,removable=on,serial=CLE',
     '-nic', 'none', '-vga', 'std', '-display', 'none', '-chardev', 'socket,id=ser,path=%s/ser,server=on,wait=off' % W, '-serial', 'chardev:ser', '-monitor', 'unix:%s/mon,server,nowait' % W, '-rtc', 'base=localtime']
if os.path.exists(W + '/v.fd'): c += ['-drive', 'if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd', '-drive', 'if=pflash,format=raw,file=%s/v.fd' % W]
q = subprocess.Popen(c); time.sleep(3); assert q.poll() is None
ser = socket.socket(socket.AF_UNIX); ser.connect(W + '/ser'); lignes = queue.Queue()
mon = socket.socket(socket.AF_UNIX); mon.connect(W + '/mon'); mon.settimeout(20)
def moniteur(x=None):
    if x: mon.sendall(x.encode() + b'\n')
    o = b''
    while not o.endswith(b'(qemu) '): o += mon.recv(4096)
    o = re.sub(rb'\x1b\[[0-9;]*[A-Za-z]', b'', o).decode(errors='replace').replace('(qemu) ', '').strip().split('\n')[1:]
    if x and any(y.strip() for y in o): note('   moniteur', x, ':', ' '.join(o).strip())
moniteur()
def lecteur():
    b = b''
    while True:
        try: d = ser.recv(65536)
        except OSError: return
        if not d: return
        b += d
        while b'\n' in b: l, b = b.split(b'\n', 1); lignes.put(l.decode(errors='replace').strip())
threading.Thread(target=lecteur, daemon=True).start()
def ps(x, t=300):
    ser.sendall(base64.b64encode(x.encode()) + b'\n'); fin = time.time() + t
    while True:
        l = lignes.get(timeout=max(1, fin - time.time()))
        if l.startswith('PRET'): raise Exception('Windows a redemarre tout seul : ' + l)
        if l.startswith('R|'): return ' // '.join(y.strip() for y in base64.b64decode(l[2:]).decode(errors='replace').splitlines() if y.strip())
def inserer(f): moniteur('change cle %s/%s.raw raw' % (W, f)); time.sleep(1); return ps('Lettre')
def retirer(quoi):              # ejecte par Windows, puis retire
    r = ps("[Ech]::Ejecter('U:')"); time.sleep(0.5); moniteur('eject -f cle'); time.sleep(1)
    if r != 'ejecte': note('   ejection,', quoi, ':', r)
def modele(n, f, marque):
    inserer('vide'); retirer('vide'); vierge('%s/%s.raw' % (W, f), 0xA11A0000 + ord(f)); l = inserer(f)
    r = ps("Formater '%s'; [Ech]::Garnir('U:', '%s', 12); [Ech]::Verifier('U:', '%s', 12); Controler '%s'" % (n, marque, marque, n)); note('   modele %s : %s %s' % (f, l, r)); retirer('modele'); copie(f + '.raw', 'm%s.raw' % f)
    if '12/12' not in r or 'SAIN' not in r: raise Exception('modele non prepare')
def second(n, quoi, temoin, strict):    # ce qui est arrive au second disque, d'abord vu de l'exterieur
    ch, eg, ou = comparer('mb.raw', 'b.raw'); note('   %s : second disque, %d secteurs changes, dont %d du premier %s' % (quoi, ch, eg, ou))
    r = ps("Lettre; [Ech]::Verifier('U:', 'ECHANGE-B', 12); Controler '%s'" % n); bon = '12/12' in r and 'SAIN' in r
    if strict:
        voir(quoi + ' : rien du premier disque sur le second', not eg and (n == 'NTFS' or ch <= temoin), '%d secteurs, %d avec ce disque insere seul' % (ch, temoin)); voir(quoi + ' : second disque sain, fichiers intacts', bon, r)
    else: note('REPERE|immediat|%s|%d secteurs changes, %d du premier|%s' % (n, ch, eg, r))
    return ch
def echange(n, facon, t, temoin):
    quoi = '%s, %s, tour %d' % (n, facon, t); copie('ma.raw', 'a.raw'); copie('mb.raw', 'b.raw'); inserer('a')
    r = ps("[Ech]::Commencer('U:', 'ECHANGE-A')"); assert r == 'commence', r
    time.sleep(0.4 + random.random() * 1.6)
    if facon == 'une seconde sans disque': moniteur('eject -f cle'); time.sleep(1)
    moniteur('change cle %s/b.raw raw' % W); time.sleep(6)
    r = ps("[Ech]::Arreter()"); note('  ', quoi, ':', r); voir(quoi + ' : aucun programme bloque', 'BLOQUES 0' in r)
    second(n, quoi, temoin, facon != 'immediat' and n != 'NTFS'); retirer('second')
    l = inserer('a'); r = ps("[Ech]::Verifier('U:', 'ECHANGE-A', 12); Controler '%s'" % n); note('   premier disque remis : %s %s' % (l, r))
    if n != 'NTFS': voir(quoi + ' : premier disque sain, fichiers d\'avant intacts', '12/12' in r and 'SAIN' in r)
    retirer('premier')
try:
    while True:
        l = lignes.get(timeout=1800)
        if l.startswith('PRET'): note(l); break
    note(ps('. C:\\kit\\echange-outils.ps1', 600)); note(ps("sc.exe query apfshfsd | Select-String STATE")); retirer('depart')
    for n in 'APFS', 'HFS+ journaled', 'HFS', 'HFS+', 'NTFS':
        try:
            note('==', n); modele(n, 'a', 'ECHANGE-A'); modele(n, 'b', 'ECHANGE-B'); copie('mb.raw', 'b.raw'); l = inserer('b'); time.sleep(6)
            temoin = second(n, n + ', insere seul', 1 << 30, False); retirer('temoin')
            for t in range(4): echange(n, 'une seconde sans disque', t, temoin)
            for t in range(3): echange(n, 'immediat', t, temoin)
        except queue.Empty: raise
        except Exception as e:
            rate += 1; note('ECHEC ARRET', n, type(e).__name__, e)
            if 'redemarre' in str(e): raise
    note('ecrans bleus :', ps('Arrets'))
except queue.Empty: rate += 1; note('ECHEC Windows ne repond plus')
except Exception as e: rate += 1; note('ECHEC ARRET', type(e).__name__, e)
mon.sendall(b'quit\n'); note('FIN : %d echec(s)' % rate); sys.exit(min(rate, 1))

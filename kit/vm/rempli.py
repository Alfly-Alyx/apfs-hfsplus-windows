#!/usr/bin/env python3
"""rempli.py FORMAT : le courant est coupe pendant que BitLocker est active sur un volume deja rempli, puis Windows redemarre avec ce disque.
Il doit demarrer, rendre tous les fichiers, finir ou recommencer. Un demarrage bloque est compte a part : la machine est alors coupee de nouveau."""
import base64, os, queue, shutil, socket, subprocess, sys, threading, time
W = '/mnt/w'; MO = 1 << 20; T0 = time.time(); rate = 0; bloques = 0; FORMAT = sys.argv[1]
SCRIPT = FORMAT.endswith('.ps1') or FORMAT == 'base'        # un essai ordinaire au lieu des coupures ; base : premier demarrage seulement, puis arret propre
DISQUE = os.environ.get('DISQUE', 'format=raw,file=%s/win.raw' % W); RESEAU = ['-nic', os.environ.get('RESEAU', 'none')]
NOM = {'APFS': 'APFS', 'HFS+ journaled': 'HFS+', 'HFS': 'HFS'}.get(FORMAT)
def note(*a): print('%4ds' % (time.time() - T0), *a, flush=True)
def copier(a, b):               # sur place : le fichier reste ouvert dans la machine
    with open(a, 'rb') as x, open(b, 'r+b') as y: shutil.copyfileobj(x, y, MO)
with open(W + '/d.raw', 'wb') as f: f.truncate(300 * MO)
class Machine:
    def __init__(self):
        c = ['qemu-system-x86_64', '-enable-kvm', '-machine', 'pc', '-smbios', 'type=1,manufacturer=QEMU,product=QEMU', '-cpu', 'host,pmu=off', '-smp', '4', '-m', '6G', '-drive', 'if=ide,index=0,cache=unsafe,' + DISQUE,
             '-device', 'ich9-ahci,id=ahci'] + ([] if SCRIPT else ['-drive', 'if=none,id=s,format=raw,file=%s/d.raw,cache=unsafe,discard=unmap' % W, '-device', 'ide-hd,bus=ahci.0,drive=s,serial=DONNEES']) + [
             *RESEAU, '-vga', 'std', '-display', 'none', '-chardev', 'socket,id=ser,path=%s/ser,server=on,wait=off' % W, '-serial', 'chardev:ser',
             '-monitor', 'unix:%s/mon,server,nowait' % W, '-rtc', 'base=localtime']
        if os.path.exists(W + '/v.fd'): c += ['-drive', 'if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd', '-drive', 'if=pflash,format=raw,file=%s/v.fd' % W]
        for n in 'ser', 'mon':
            if os.path.exists(W + '/' + n): os.unlink(W + '/' + n)
        self.q = subprocess.Popen(c); time.sleep(3); assert self.q.poll() is None
        self.ser = socket.socket(socket.AF_UNIX); self.ser.connect(W + '/ser'); self.lignes = queue.Queue(); threading.Thread(target=self.lire, daemon=True).start()
    def lire(self):
        b = b''
        while True:
            try: d = self.ser.recv(65536)
            except OSError: return
            if not d: return
            b += d
            while b'\n' in b: l, b = b.split(b'\n', 1); self.lignes.put(l.decode(errors='replace').strip())
    def pret(self, t):          # faux : rien avant la fin du delai
        fin = time.time() + t
        while True:
            try: l = self.lignes.get(timeout=max(1, fin - time.time()))
            except queue.Empty: return None
            if l.startswith('PRET'): return l
            if time.time() > fin: return None
    def ps(self, x, t=600):
        self.ser.sendall(base64.b64encode(x.encode()) + b'\n'); fin = time.time() + t
        while True:
            l = self.lignes.get(timeout=max(1, fin - time.time()))
            if l.startswith('PRET'): raise Exception('Windows a redemarre tout seul : ' + l)
            if l.startswith('R|'): return base64.b64decode(l[2:]).decode(errors='replace')
    def couper(self): self.q.kill(); self.q.wait(); self.ser.close()
    def image(self):
        s = socket.socket(socket.AF_UNIX); s.connect(W + '/mon'); s.sendall(('screendump %s/e.ppm\n' % W).encode()); time.sleep(2); s.close()
        subprocess.run(['convert', W + '/e.ppm', '-resize', '640x', '-quality', '40', W + '/e.jpg'])
        with open(W + '/e.jpg', 'rb') as f: t = base64.b64encode(f.read()).decode()
        for i in range(0, len(t), 4000): print('IMAGE bloque%d %s' % (bloques, t[i:i + 4000]))
def dire(titre, m, x, t=600):
    global rate; r = m.ps(x, t); note('   %s : %s' % (titre, ' // '.join(y.strip() for y in r.splitlines() if y.strip()) or 'rien')); rate += r.count('ECHEC'); return r
def voir(quoi, ok, r=''):
    global rate; note(('OK    ' if ok else 'ECHEC ') + quoi, r); rate += not ok
def demarrer():                 # apres une coupure : un demarrage bloque se voit au bout de 5 minutes
    global bloques
    m = Machine(); l = m.pret(300)
    if l: return m, l, False
    bloques += 1; m.image(); m.couper(); m = Machine(); l = m.pret(600)
    if not l: m.image(); raise Exception('Windows ne demarre plus')
    return m, l, True
def script():
    try: un()
    except Exception as e:
        if 'redemarre' in str(e): note('   ecran bleu :', M.ps("Get-WinEvent -FilterHashtable @{LogName='System'; Id=1001} -MaxEvents 1 -ErrorAction SilentlyContinue | ForEach-Object Message; (Get-ItemProperty HKLM:\\SYSTEM\\CurrentControlSet\\Services\\apfshfsd\\Trace -ErrorAction SilentlyContinue) | Out-String -Width 9999", 300))
        raise
def un():
    global M
    global rate
    if FORMAT == 'base':
        m = Machine(); l = m.pret(1800); assert l, 'Windows ne demarre pas'; note(l); note(m.ps("Get-Content C:\\kit\\bitlocker.txt; Get-NetAdapter | Format-Table Name, Status; shutdown /s /t 2")); m.q.wait(600); return
    m = Machine(); l = m.pret(600)
    if not l: note('   demarrage trop long, recommence'); m.image(); m.couper(); m = Machine(); l = m.pret(1200)
    assert l, 'Windows ne demarre pas'; note(l); M = m; note(m.ps("Essayer '%s'" % FORMAT)); fin = time.time() + 5400; vide = 0
    while time.time() < fin:
        time.sleep(10); r = m.ps('Suite', 120); print(r, flush=True) if r else None
        if '\nFINI ' in '\n' + r: x = r.split('FINI ')[-1].split()[0]; rate = int(x) if x.isdigit() else 1; return m.couper()
        vide = 0 if r else vide + 1
        if vide in (6, 30): note('   rien depuis %d s : %s' % (vide * 10, m.ps("Get-ItemProperty HKLM:\\SYSTEM\\CurrentControlSet\\Services\\apfshfsd\\Trace -ErrorAction SilentlyContinue | Format-List blo* | Out-String -Width 9999; $b = [IO.File]::ReadAllBytes('C:\\Windows\\System32\\ntoskrnl.exe'); $t = [Text.Encoding]::GetEncoding(28591).GetString($b); $i = $t.LastIndexOf('RSDS', $t.LastIndexOf('ntkrnlmp.pdb', [StringComparison]::Ordinal), [StringComparison]::Ordinal); 'RSDS ' + [BitConverter]::ToString($b, $i + 4, 20)", 120)))
        if vide == 60: m.image(); break
    raise Exception("l'essai ne finit pas")
def main():
    global rate
    m = Machine(); l = m.pret(1800); assert l, 'Windows ne demarre pas'; note(l)
    dire('BitLocker', m, "(Get-Content C:\\kit\\bitlocker.txt) -join ' '"); dire('volume', m, "Lettre; Garnir '%s' '%s'; Garder; Sain 'garni'; Partir" % (NOM, FORMAT))
    assert not rate, 'volume non prepare'
    shutil.copyfile(W + '/d.raw', W + '/modele.raw'); arrets = 0
    # quand, puis combien de millisecondes apres
    for utile, quand, ms in [('non', 'masque', 0), ('non', 'masque', 300), ('non', 'masque', 900), ('oui', 'masque', 1500), ('non', 'BitLocker', 0), ('non', 'BitLocker', 150), ('oui', 'BitLocker', 50),
                             ('non', 'BitLocker', 400), ('non', 'BitLocker', 800), ('oui', 'BitLocker', 700), ('non', 'BitLocker', 1500), ('non', 'BitLocker', 3000)]:
        cas = 'coupure %d ms apres %s, espace utilise seulement : %s' % (ms, quand, utile); note('==', cas)
        m.ps('Partir'); copier(W + '/modele.raw', W + '/d.raw'); r = dire('avant', m, 'Lettre; Rappeler; "$(Premier) $(Abimes)"')
        r = m.ps("Partir-Activer '%s' '%s' %d" % (utile, quand, ms)); m.couper(); note('   au moment de la coupure :', r)
        m, l, bloque = demarrer(); note('  ', l, '; DEMARRAGE BLOQUE, puis coupe et relance' if bloque else '')
        r = dire('au demarrage', m, "Rappeler; Lettre; \"$(Premier), $(Etat)\"; if ((Etat) -like '* Locked') { $null = Unlock-BitLocker V: -Password $mot; Start-Sleep 2 }; \"INFOS $([Cle]::Infos('V:\\')) ; ABIMES $(Abimes) ; $(Premier)\"")
        voir(cas + ' : le notre, intact', 'INFOS %s Rempli ;' % NOM in r and 'ABIMES 0 sur' in r)
        r = dire('ecriture et suite', m, "Creer 'V:\\apres.txt'; Attendre-Fin; \"$(Premier) ; ABIMES $(Abimes)\"; Sain 'apres'"); voir(cas + ' : ecriture, fin, verification', 'ecrit' in r and 'ABIMES 0 sur' in r and 'pas fini' not in r)
        if 'BitLocker ; ABIMES' not in r:
            r = dire('activation recommencee', m, "$p = Activer '%s'; $null = $p.WaitForExit(120000); \"$(Reponse)\"; Attendre-Fin; \"$(Premier) ; ABIMES $(Abimes)\"; Sain 'recommence'" % utile); voir(cas + ' : activation recommencee', 'BitLocker ; ABIMES 0 sur' in r)
        dire('evenements', m, "$script:depuis = (Get-Date).AddMinutes(-6); Evts", 120)
    m.couper()
try: script() if SCRIPT else main()
except queue.Empty: rate += 1; note('ECHEC Windows ne repond plus')
except Exception as e: rate += 1; note('ECHEC ARRET', type(e).__name__, e)
note('demarrages bloques : %d' % bloques); note('FIN : %d echec(s)' % rate); sys.exit(min(rate, 1))

# Une ecriture annoncee reussie peut-elle etre perdue quand un disque chiffre est arrache ? Memes gestes sur NTFS et sur nos formats.
# Coffre VeraCrypt dans un fichier : retire de force par VeraCrypt, ou emporte avec le disque qui porte ce fichier.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\coffre.ps1"
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public class Ecrivain {         // ajoute des blocs numerotes ; ne compte que ceux dont Windows a annonce la reussite
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool FlushFileBuffers(SafeFileHandle h);
    public int Annonces; public string Fin = "en cours"; Thread t;
    public Ecrivain(string f, string mode) {
        t = new Thread(() => {
            using (var h = CreateFile(f, 0x40000000, 3, IntPtr.Zero, 2, mode == "direct" ? 0x80000000u : 0u, IntPtr.Zero)) {
                if (h.IsInvalid) { Fin = "ouverture " + Marshal.GetLastWin32Error(); return; }
                var b = new byte[4096]; int n;
                for (int i = 1; i < 400000 && !stop; i++) {
                    for (int k = 0; k < 4096; k += 4) BitConverter.GetBytes(i).CopyTo(b, k);
                    if (!WriteFile(h, b, 4096, out n, IntPtr.Zero) || n != 4096) { Fin = "ecriture " + Marshal.GetLastWin32Error(); return; }
                    if (mode == "vide" && !FlushFileBuffers(h)) { Fin = "vidage " + Marshal.GetLastWin32Error(); return; }
                    Annonces = i; if (mode == "cache") Thread.Sleep(2);
                }
                Fin = "fini";
            }
        }); t.IsBackground = true; t.Start();
    }
    volatile bool stop; public void Finir() { stop = true; t.Join(8000); }
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    /* FSCTL_LOCK_VOLUME pendant que le fichier est ouvert, comme le font chkdsk ou une ejection : refuse. Rend le nombre de refus. */
    public static int Verrous(string d, int fois) {
        int refus = 0, n; for (int i = 0; i < fois; i++) { using (var h = CreateFile(@"\\.\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (!DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero)) refus++; Thread.Sleep(15); }
        return refus;
    }
    public bool Attendre(int ms) { return t.Join(ms); }
    public static int Presents(string f) {
        byte[] b; try { b = File.ReadAllBytes(f); } catch (Exception) { return -1; }
        int i = 0; for (; (i + 1) * 4096 <= b.Length; i++) for (int k = 0; k < 4096; k += 4) if (BitConverter.ToInt32(b, i * 4096 + k) != i + 1) return i;
        return i;
    }
}
'@
@('create vdisk file=C:\essai\porteur.vhdx maximum=400 type=expandable', 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=W') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null
foreach ($x in @(('NTFS', 'NTFS'), ('APFS', 'APFS'), ('HFS+ journaled', 'HFS+'), ('HFS+', 'HFS+'))) {
    $n, $fs = $x; $c = 'a' + ($n -replace '\W', '')
    Note "== $n"
    Voir 'conteneur cree' { Vera 'VeraCrypt Format.exe' "/create C:\essai\$c.hc /size 80M /password essai-seulement /encryption AES /hash sha-512 /filesystem None /silent" } 0
    $null = Monter $c
    if ($n -eq 'NTFS') { cmd /c 'format V: /fs:ntfs /q /y /v:Coffre >nul 2>&1'; Voir 'formate' { [Cle]::Infos('V:\') } 'NTFS Coffre' }
    else { Voir 'formate' { [Fmt]::Faire((Get-ItemProperty "$cleVF\$n").Library, '\??\V:', $n, 'Coffre') } 0 }
    $null = Demonter
    $null = Monter $c; $e = [Ecrivain]::new('V:\verrou.bin', 'cache'); Start-Sleep 1; $k = [Ecrivain]::Verrous('V:', 150); $e.Finir()
    $vu = [Ecrivain]::Presents('V:\verrou.bin'); Note "   $n, verrou refuse $k fois sur 150 : $($e.Annonces) blocs annonces, $vu presents, fin : $($e.Fin)"
    if ($n -ne 'NTFS') { Voir 'verrou refuse pendant une ecriture : rien n''est perdu' { "$k $($vu -ge $e.Annonces) $($e.Fin)" } '150 True fini' }
    Remove-Item 'V:\verrou.bin' -ErrorAction SilentlyContinue; $null = Demonter
    foreach ($geste in 'retire par VeraCrypt', 'disque porteur arrache') {
        foreach ($mode in 'direct', 'vide', 'cache') {
            if ($geste -ne 'retire par VeraCrypt') { Copy-Item "C:\essai\$c.hc" "W:\$c.hc" -Force; Write-VolumeCache W; $null = Vera 'VeraCrypt.exe' "/volume W:\$c.hc /letter V /password essai-seulement /silent /quit"; for ($t = 0; $t -lt 40 -and -not (Test-Path V:); $t++) { Start-Sleep -Milliseconds 250 } }
            else { $null = Monter $c }
            $e = [Ecrivain]::new("V:\$mode.bin", $mode); Start-Sleep 3; $avant = $e.Annonces
            if ($geste -ne 'retire par VeraCrypt') { Disque porteur 'detach vdisk' | Out-Null; Start-Sleep 2; $e.Attendre(8000) | Out-Null; $null = Demonter '/force'; Disque porteur 'attach vdisk' | Out-Null; Start-Sleep 2; Copy-Item "W:\$c.hc" "C:\essai\$c.hc" -Force }
            else { $null = Demonter '/force'; $e.Attendre(8000) | Out-Null }
            $null = Monter $c; $vu = [Ecrivain]::Presents("V:\$mode.bin")
            Note "   $n, $geste, $mode : $($e.Annonces) blocs annonces ($avant avant le geste), $vu presents, perdus $([Math]::Max(0, $e.Annonces - $vu)), fin : $($e.Fin)"
            if ($n -ne 'NTFS') {
                if ($mode -ne 'cache' -or $geste -match 'VeraCrypt') { Voir "$geste, $mode : rien d'annonce n'est perdu" { $vu -ge $e.Annonces } }
                for ($t = 0; $t -lt 5; $t++) { Lancer "$Kit\apfshfs-disk.exe" 'V: /C'; if ($script:sortie -notmatch 'in use by a program') { break }; Start-Sleep 2 }; Voir "$geste, $mode : volume sain" { $script:code } 0
            }
            Remove-Item "V:\$mode.bin" -ErrorAction SilentlyContinue; $null = Demonter
        }
    }
}
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

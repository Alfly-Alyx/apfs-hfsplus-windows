# Un disque qui refuse des ecritures. -Refus protege : le disque passe en lecture seule apres le sixieme fichier, et reste present. -Refus plein :
# disque extensible dont la place reelle manque ; Windows le retire au premier refus, comme un arrachage. 13 fichiers copies ; que disent la copie, FlushFileBuffers
# et Windows, et que reste-t-il ? NTFS et FAT32 servent de repere. Ensuite la place revient : les donnees gardees en memoire sont-elles ecrites ?
param([string]$Kit, [string]$Mode = 'interne', [string]$Refus = 'protege')
. "$Kit\vitesse-commun.ps1"
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class R {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool FlushFileBuffers(SafeFileHandle h);
    [DllImport("kernel32", SetLastError = true)] static extern bool CloseHandle(IntPtr h);
    public static int Taille = 3000000; static byte[] C(int i) { var b = new byte[Taille]; new Random(900 + i).NextBytes(b); return b; }
    /* Ouvrir, ecrire par 1 Mo, fermer, et vider avant de fermer si on le demande. */
    static string Un(string f, int i, bool vider) {
        int n; var h = CreateFile(f, 0x40000000, 7, IntPtr.Zero, 2, 0, IntPtr.Zero); if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
        string s = ""; var c = C(i); var b = new byte[1 << 20];
        for (int k = 0; k < c.Length && s == ""; k += b.Length) { int l = Math.Min(b.Length, c.Length - k); Buffer.BlockCopy(c, k, b, 0, l); if (!WriteFile(h, b, l, out n, IntPtr.Zero)) s = "ecriture " + Marshal.GetLastWin32Error(); }
        if (vider) s += (s == "" ? "" : ", ") + "vidage " + (FlushFileBuffers(h) ? 0 : Marshal.GetLastWin32Error());
        IntPtr q = h.DangerousGetHandle(); h.SetHandleAsInvalid(); if (!CloseHandle(q)) s += " fermeture " + Marshal.GetLastWin32Error(); return s;
    }
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    /* IOCTL_DISK_SET_DISK_ATTRIBUTES, DISK_ATTRIBUTE_READ_ONLY */
    public static string Proteger(int disque, bool oui) {
        int n; var b = new byte[40]; b[0] = 40; b[8] = (byte)(oui ? 2 : 0); b[16] = 2;
        using (var h = CreateFile(@"\\.\PhysicalDrive" + disque, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(h, 0x7C0F4, b, 40, null, 0, out n, IntPtr.Zero) ? "fait" : "erreur " + Marshal.GetLastWin32Error();
    }
    public static string Copier(string d, int de, int a, bool vider = false) { string s = ""; for (int i = de; i < a; i++) { string e = Un(d + "\\f" + i, i, vider); if (e != "" && e != "vidage 0") s += " f" + i + ":" + e; } return s == "" ? "aucune erreur" : s; }
    /* FlushFileBuffers sur chaque fichier deja ferme, rouvert. */
    public static string Revider(string d) {
        string s = ""; for (int i = 0; i < 13; i++) using (var h = CreateFile(d + "\\f" + i, 0x40000000, 7, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) s += " f" + i + ":ouverture " + Marshal.GetLastWin32Error(); else if (!FlushFileBuffers(h)) s += " f" + i + ":" + Marshal.GetLastWin32Error(); }
        return s == "" ? "aucune erreur" : s;
    }
    /* Ajouts sans cache : bloc k rempli de l'octet 1 + k % 200. Remplir laisse sur le disque des octets 0xEE, qui ne doivent jamais reapparaitre. */
    const int B = 65536; static IntPtr Tampon(int v) { IntPtr p = new IntPtr(((long)Marshal.AllocHGlobal(2 * B) + B - 1) & ~(long)(B - 1)); for (int i = 0; i < B; i++) Marshal.WriteByte(p, i, (byte)v); return p; }
    [DllImport("kernel32", SetLastError = true, EntryPoint = "WriteFile")] static extern bool Ecrit(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    public static string Remplir(string d, int mo) {
        var b = new byte[1 << 20]; for (int i = 0; i < b.Length; i++) b[i] = 0xEE;
        using (var h = CreateFile(d + "\\vieux", 0x40000000, 0, IntPtr.Zero, 2, 0, IntPtr.Zero)) { int n; for (int i = 0; i < mo; i++) if (!WriteFile(h, b, b.Length, out n, IntPtr.Zero)) return "remplir " + Marshal.GetLastWin32Error(); FlushFileBuffers(h); }
        File.Delete(d + "\\vieux"); return "rempli";
    }
    /* options : 0x20000000 sans cache, 0x80000000 ecriture immediate. */
    public static string Ajouter(string f, int blocs, int pause, uint options) {
        using (var h = CreateFile(f, 0x40000000, 7, IntPtr.Zero, 4, options, IntPtr.Zero)) {
            if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
            int n, k = (int)(new FileInfo(f).Length / B), fin = k + blocs; using (var s = new FileStream(h, FileAccess.Write, 1, false)) {
                s.Seek(0, SeekOrigin.End);
                for (; k < fin; k++) { if (!Ecrit(h, Tampon(1 + k % 200), B, out n, IntPtr.Zero)) return "erreur " + Marshal.GetLastWin32Error() + ", taille par ce programme " + s.Length / B + " blocs"; if (pause > 0) System.Threading.Thread.Sleep(pause); }
            }
        }
        return "ajoute";
    }
    /* 900 ajouts dans un fil ; au bout de ms, le disque refuse tout. */
    public static string Coupe(string f, int disque, int ms, uint options) {
        string r = "PAS FINI"; var t = new System.Threading.Thread(() => { try { r = Ajouter(f, 900, 5, options); } catch (Exception e) { r = e.Message; } }); t.IsBackground = true; t.Start();
        System.Threading.Thread.Sleep(ms); string p = Proteger(disque, true); t.Join(60000); return "coupe a " + ms + " ms (" + p + ") : " + r;
    }
    public static string Relire(string f) {
        byte[] b; try { using (var s = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) { b = new byte[s.Length]; int o = 0, n; while (o < b.Length && (n = s.Read(b, o, b.Length - o)) > 0) o += n; } } catch (Exception e) { return "illisible : " + e.Message; }
        int faux = 0, vieux = 0; for (int i = 0; i < b.Length; i++) { if (b[i] != 1 + i / B % 200) faux++; if (b[i] == 0xEE) vieux++; }
        return b.Length / (double)B + " blocs, " + faux + " octets faux dont " + vieux + " anciens";
    }
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    /* Verrouiller puis demonter, en disant ce que dure chaque demande ; au plus s secondes. */
    public static string Demonter(string d, int s) {
        string r = ""; bool fini = false; var t = new System.Threading.Thread(() => {
            int n; using (var h = CreateFile(@"\\.\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
                bool ok = false; for (int i = 0; i < 40 && !ok; i++) { r += " verrou"; var w = System.Diagnostics.Stopwatch.StartNew(); ok = DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero); r += ":" + (ok ? 0 : Marshal.GetLastWin32Error()) + " en " + w.ElapsedMilliseconds / 1000 + " s"; if (!ok) System.Threading.Thread.Sleep(500); }
                r += " demontage"; ok = DeviceIoControl(h, 0x90020, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero); r += ":" + (ok ? 0 : Marshal.GetLastWin32Error());
            }
            try { Directory.GetFiles(d + "\\"); } catch (Exception e) { r += " " + e.Message; } fini = true;
        }); t.IsBackground = true; t.Start(); t.Join(s * 1000); return (fini ? "fait :" : "PAS FINI :") + r;
    }
    public static string Etendre(string f, int blocs) { try { using (var s = new FileStream(f, FileMode.Open, FileAccess.Write, FileShare.ReadWrite)) s.SetLength(s.Length + (long)blocs * B); return "etendu"; } catch (Exception e) { return "refuse : " + e.Message; } }
    public static string Vider(string d) { return Un(d + "\\vide", 50, true); }
    public static string Lire(string d) {
        int bons = 0; string faux = "";
        for (int i = 0; i < 13; i++) {
            byte[] b, c = C(i); try { b = File.ReadAllBytes(d + "\\f" + i); } catch (Exception e) { faux += " f" + i + ":" + (e is FileNotFoundException ? "absent" : "illisible " + (Marshal.GetHRForException(e) & 0xFFFF)); continue; }
            int k = 0; while (k < b.Length && k < c.Length && b[k] == c[k]) k++;
            if (k == c.Length && b.Length == k) bons++; else faux += " f" + i + ":" + b.Length + " octets, bons jusqu'a " + k;
        }
        return bons + "/13 bons" + faux;
    }
}
'@
$null = [V]; $h = 'C:\essai\hote.vhdx'
@("select vdisk file=$ou", 'detach vdisk', "create vdisk file=$h maximum=400 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=W') | Set-Content C:\essai\h.txt -Encoding ascii
$null = diskpart /s C:\essai\h.txt; if (-not (Test-Path W:\)) { Note 'ARRET hote absent'; exit 1 }
function Journal($de) {
    Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $de } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -notmatch 'Service Control|VDS|Virtual Disk|Kernel-General|FilterManager|WindowsUpdate|Time-Service|DistributedCOM' } |
        Group-Object Id, ProviderName | ForEach-Object { $x = $_.Group[-1]; Note "      evenement $($x.Id) $($x.ProviderName) x$($_.Count) : $(("$($x.Message) [$(@($x.Properties | ForEach-Object { if ($_.Value -isnot [byte[]]) { $_.Value } }) -join ',')]" -replace '\s+', ' ').PadRight(330).Substring(0, 330).Trim())"
            if ($_.Count -gt 1 -and $x.Id -in 26, 50) { Note "         $((@($_.Group | ForEach-Object { $_.Properties | ForEach-Object { if ("$($_.Value)" -match '(HarddiskVolume\S+|V:\S*)') { $matches[1] } } }) | Sort-Object | Group-Object | ForEach-Object { "$($_.Name) x$($_.Count)" }) -join ' ')" } }
}
function Neuf($n, $usb) {
    @('select vdisk file=W:\v.vhd', 'detach vdisk') | Set-Content C:\essai\x.txt -Encoding ascii; $null = diskpart /s C:\essai\x.txt; Remove-Item W:\v.vhd -Force -ErrorAction SilentlyContinue
    @('create vdisk file=W:\v.vhd maximum=300 type=fixed', 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V') | Set-Content C:\essai\x.txt -Encoding ascii; $null = diskpart /s C:\essai\x.txt
    $null = Formater $n; $k = (Get-Partition -DriveLetter V).DiskNumber; $null = [V]::Declarer($k, $usb); [V]::Froid('V:'); $null = [R]::Remplir('V:', 200); [V]::Froid('V:'); $k
}
# Ajouts sans cache. ajout : le disque refuse le sixieme bloc. coupure : il refuse tout a un instant quelconque de 900 ajouts, comme si le courant etait coupe.
if ($Refus -in 'ajout', 'coupure') {
    foreach ($n in 'NTFS', 'FAT32', 'APFS', 'HFS+ journaled', 'HFS+', 'HFS') { foreach ($opt in 0x20000000L, 0xA0000000L) { foreach ($tour in 1..$(if ($Refus -eq 'ajout') { 1 } else { 3 })) { foreach ($usb in 0, 1) {
        $nom = "$n, $(if ($opt -gt 0x20000000L) { 'ecriture immediate' } else { 'sans cache' }), $(if ($usb) { 'suppression rapide' } else { 'interne' })"
        try {
            $k = Neuf $n $usb; $lus = @()
            if ($Refus -eq 'ajout') {
                $a = [R]::Ajouter('V:\a', 5, 0, $opt); [V]::Froid('V:'); $null = [R]::Proteger($k, $true)
                $b = [R]::Ajouter('V:\a', 1, 0, $opt); $lus += [R]::Relire('V:\a'); $null = [R]::Proteger($k, $false); Start-Sleep 6; $lus += [R]::Relire('V:\a')
                $e = [R]::Etendre('V:\a', 3); $lus += [R]::Relire('V:\a'); [V]::Froid('V:'); $lus += [R]::Relire('V:\a')
                Note "AJOUT|$nom|$a, puis disque en refus : $b|aussitot $($lus[0])|disque remis $($lus[1])|$e, $($lus[2])|remonte $($lus[3])"
                $faux = "$($lus -join '|')" -match 'dont [1-9]' -or $lus[0] -notmatch '^5 blocs' -or $lus[1] -notmatch '^5 blocs'
            } else {
                $r = [R]::Coupe('V:\a', $k, 700 + 611 * $tour, $opt); $d = [R]::Demonter('V:', 100); $null = [R]::Proteger($k, $false)
                @('select vdisk file=W:\v.vhd', 'detach vdisk', 'attach vdisk') | Set-Content C:\essai\x.txt -Encoding ascii; $null = diskpart /s C:\essai\x.txt; for ($i = 0; $i -lt 40 -and -not (Test-Path V:\); $i++) { Start-Sleep -Milliseconds 250 }
                $lus += [R]::Relire('V:\a'); Note "COUPURE|$nom|tour $tour|$r|$d|$($lus[0])"; $faux = $lus[0] -notmatch ' 0 octets faux'
            }
            if ($n -notin 'NTFS', 'FAT32') { $x = & "$Kit\apfshfs-disk.exe" V: /C 2>&1 | Out-String; if ($LASTEXITCODE -or $faux) { $rate++; Note "   ECHEC, verification $LASTEXITCODE : $($x -replace '\s+', ' ')" } }
        } catch { Note "   exception, $nom : $($_.Exception.Message)"; $rate++ }
    } } } }
    Note "FIN : $rate echec(s)"; exit [Math]::Min($rate, 1)
}
foreach ($regle in 'interne', 'usb') { foreach ($n in 'NTFS', 'FAT32', 'APFS', 'HFS+ journaled', 'HFS+', 'HFS') { foreach ($rendre in $false, $true) {
    if ($regle -eq 'usb' -and $rendre) { continue }
    try {
        @('select vdisk file=W:\v.vhd', 'detach vdisk') | Set-Content C:\essai\x.txt -Encoding ascii; $null = diskpart /s C:\essai\x.txt; Remove-Item W:\v.vhd, W:\plein -Force -ErrorAction SilentlyContinue
        @("create vdisk file=W:\v.vhd maximum=$(if ($Refus -eq 'plein') { 1024 } else { 300 }) type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V') | Set-Content C:\essai\x.txt -Encoding ascii; $null = diskpart /s C:\essai\x.txt
        $t = Formater $n; $k = (Get-Partition -DriveLetter V).DiskNumber; $o = [V]::Declarer($k, $(if ($regle -eq 'usb') { 1 } else { 0 })); [V]::Froid('V:'); [V]::Vider('V:')
        if ($Refus -eq 'plein') { $libre = (Get-PSDrive W).Free; $null = fsutil file createnew W:\plein ($libre - 16MB) }
        Note "$regle $n ($t, $o), place reelle $([int]((Get-PSDrive W).Free / 1MB)) Mo, puis $(if ($rendre) { 'place rendue' } else { 'refus permanent' })"
        $de = Get-Date; $m = [Diagnostics.Stopwatch]::StartNew()
        if ($Refus -eq 'plein') { $c = [R]::Copier('V:', 0, 13) } else { $c = [R]::Copier('V:', 0, 6); [V]::Vider('V:'); $c += " ; protege : $([R]::Proteger($k, $true)) ; " + [R]::Copier('V:', 6, 13) }
        Note "   copie : $c ($($m.ElapsedMilliseconds) ms)"; Start-Sleep 12
        Journal $de; $de = Get-Date
        Note "   ecriture suivie de FlushFileBuffers : $([R]::Vider('V:'))"; Note "   relu par le cache : $([R]::Lire('V:'))"
        if ($rendre) { if ($Refus -eq 'plein') { Remove-Item W:\plein } else { Note "   protection retiree : $([R]::Proteger($k, $false))" }; Start-Sleep 8 }
        try { [V]::Froid('V:') } catch { Note "   demontage : $($_.Exception.Message)" }
        $lu = [R]::Lire('V:'); Note "   relu apres demontage : $lu"; Journal $de
        if ($n -notin 'NTFS', 'FAT32') { $p = Start-Process "$Kit\apfshfs-disk.exe" 'V: /C' -PassThru -Wait -WindowStyle Hidden; Note "   verification du volume : code $($p.ExitCode)"; if ($p.ExitCode -and $Refus -ne 'plein') { $rate++ } }
    } catch { Note "   exception : $($_.Exception.Message)"; $rate++ }
} } }
Note "FIN : $rate echec(s)"; exit [Math]::Min($rate, 1)

# Commun a chiffres.ps1 et veracrypt.ps1 : outils d'essai, puis installation du driver. $Kit vient de l'appelant.
$pc = Get-CimInstance Win32_ComputerSystem
if ("$($pc.Manufacturer) $($pc.Model)" -notmatch 'Virtual|VMware|QEMU|KVM|innotek|Parallels|Xen') { "A lancer uniquement dans une machine virtuelle ($($pc.Manufacturer) $($pc.Model))."; exit 1 }
$ErrorActionPreference = 'Continue'
$utf8 = New-Object Text.UTF8Encoding($false); [Console]::OutputEncoding = $utf8
$script:rate = 0; $montre = [Diagnostics.Stopwatch]::StartNew(); $debut = Get-Date
function Note($m) { [Console]::WriteLine("$([int]$montre.Elapsed.TotalSeconds)s $m") }
function Voir($quoi, [scriptblock]$essai, $attendu = $true) {     # aucun nom court ici : $essai verrait $b ou $r d'ici, pas de l'appelant
    try { $r = & $essai } catch { $r = "exception : $($_.Exception.Message)" }
    if ("$r" -eq "$attendu") { Note "OK    $quoi" } else { $script:rate++; Note "ECHEC $quoi : '$r' au lieu de '$attendu'" }
}
function Disque($n, $quoi) { @("select vdisk file=`"C:\essai\$n.vhdx`"") + $quoi | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-String }
function Hache($f) { (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash }
function Octets($n, $graine) { $b = [byte[]]::new($n); (New-Object Random $graine).NextBytes($b); , $b }
function Lancer($exe, $arg) {
    $o = 'C:\essai\sortie.txt'
    $p = Start-Process $exe $arg -NoNewWindow -PassThru -RedirectStandardOutput $o -RedirectStandardError "$o.err"; $null = $p.Handle
    if (-not $p.WaitForExit(60000)) { $p.Kill(); $code = 'trop long' } else { $code = $p.ExitCode }
    Note "--- $exe $arg : code $code"
    Get-Content $o, "$o.err" -ErrorAction SilentlyContinue | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ } | Select-Object -First 14 | ForEach-Object { "    $_" }
    $script:code = $code; $script:sortie = (Get-Content $o -Raw) -replace "`0", ''
}
Add-Type @'
using System; using System.IO; using System.Text; using System.Security.Cryptography; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Cle {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool GetVolumeInformation(string r, StringBuilder n, int nl, out uint serie, out uint max, out uint f, StringBuilder fs, int fl);
    [DllImport("kernel32")] static extern IntPtr VirtualAlloc(IntPtr a, IntPtr s, uint t, uint p);
    [DllImport("kernel32")] static extern IntPtr GetCurrentProcess();
    [DllImport("advapi32", SetLastError = true)] static extern bool OpenProcessToken(IntPtr p, uint a, out IntPtr t);
    [DllImport("advapi32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool LookupPrivilegeValue(string s, string n, out long l);
    [DllImport("advapi32", SetLastError = true)] static extern bool AdjustTokenPrivileges(IntPtr t, bool non, byte[] p, int l, IntPtr a, IntPtr b);
    /* Le droit que le driver exige pour rendre les cles : le compte administrateur l'a, encore faut-il l'activer. */
    public static void Droit() {
        IntPtr t; long l; var p = new byte[16]; p[0] = 1; p[12] = 2;
        if (!OpenProcessToken(GetCurrentProcess(), 0x20, out t) || !LookupPrivilegeValue(null, "SeManageVolumePrivilege", out l)) return;
        BitConverter.GetBytes(l).CopyTo(p, 4); AdjustTokenPrivileges(t, false, p, 0, IntPtr.Zero, IntPtr.Zero);
    }
    static string Err() { return "erreur " + Marshal.GetLastWin32Error(); }
    static string Demande(string ou, uint acces, uint code, byte[] entree, byte[] sortie, out int n) {
        using (var h = CreateFile(ou, acces, 3, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) {
            n = 0; if (h.IsInvalid) return "ouverture, " + Err();
            return DeviceIoControl(h, code, entree, entree == null ? 0 : entree.Length, sortie, sortie == null ? 0 : sortie.Length, out n, IntPtr.Zero) ? "fait" : Err();
        }
    }
    static byte[] Mot(string m) { var u = Encoding.UTF8.GetBytes(m); var b = new byte[16 + u.Length]; b[0] = 1; BitConverter.GetBytes(u.Length).CopyTo(b, 8); u.CopyTo(b, 16); return b; }
    /* ou : \\.\X: (le volume) ou X:\ (sa racine) */
    public static string Ouvrir(string ou, string mot) { int n; return Demande(ou, ou[0] == '\\' ? 0x80000000u : 1u, 0x9284C, Mot(mot), null, out n); }
    public static string Brut(string ou, byte[] b) { int n; return Demande(ou, 0x80000000u, 0x9284C, b, null, out n); }
    public static string Cles(string d) { int n; var o = new byte[4800]; Droit(); string r = Demande(@"\\.\" + d, 0x80000000u, 0x92850, null, o, out n); return r + " " + n / 48; }
    public static string Sale(string d) { int n; var o = new byte[4]; string r = Demande(@"\\.\" + d, 0x80000000u, 0x90078, null, o, out n); return r == "fait" ? (o[0] & 1).ToString() : r; }
    public static string Trim(string d) { int n; var o = new byte[16]; string r = Demande(@"\\.\" + d, 0xC0000000u, 0x9A840, null, o, out n); return r == "fait" ? "fait " + (BitConverter.ToInt64(o, 0) > 0) : r; }
    /* Debut du volume sur son disque ; tres grand s'il est inconnu. */
    public static long Debut(string d) { int n; var o = new byte[64]; return Demande(@"\\.\" + d, 0, 0x560000, null, o, out n) == "fait" ? BitConverter.ToInt64(o, 16) : long.MaxValue; }
    /* "verrouilles deverrouilles", par le dossier racine */
    public static string Etat(string d) { int n; var o = new byte[8]; string r = Demande(d + "\\", 0x80, 0x92854, null, o, out n); return r == "fait" ? BitConverter.ToInt32(o, 0) + " " + BitConverter.ToInt32(o, 4) : r; }
    public static string Fermer(string d) { int n; return Demande(d + "\\", 0x80, 0x92858, null, null, out n); }
    public static string Infos(string r) { var n = new StringBuilder(64); var fs = new StringBuilder(64); uint s, m, f; return GetVolumeInformation(r, n, 64, out s, out m, out f, fs, 64) ? fs + " " + n + ((f & 0x80000) != 0 ? " lecture seule" : "") : Err(); }
    static SafeFileHandle Lire(string f) { return CreateFile(f, 0x80000000, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero); }
    /* Tous les octets du volume, tels qu'ils sont sur le disque : empreinte, et nombre de passages de "marque". */
    public static string Disque(string d, string marque) {
        const int L = 1 << 20; IntPtr p = VirtualAlloc(IntPtr.Zero, (IntPtr)L, 0x3000, 4); var b = new byte[L]; int n, vus = 0; var m = Encoding.ASCII.GetBytes(marque);
        using (var h = Lire(@"\\.\" + d)) using (var s = SHA256.Create()) {
            if (h.IsInvalid) return Err();
            while (ReadFile(h, p, L, out n, IntPtr.Zero) && n > 0) {
                Marshal.Copy(p, b, 0, n); s.TransformBlock(b, 0, n, b, 0);
                for (int i = 0; m.Length > 0 && i + m.Length <= n; i++) if (b[i] == m[0]) { int k = 1; while (k < m.Length && b[i + k] == m[k]) k++; if (k == m.Length) vus++; }
            }
            s.TransformFinalBlock(b, 0, 0); return m.Length > 0 ? vus.ToString() : BitConverter.ToString(s.Hash).Replace("-", "").ToLower();
        }
    }
    static string Somme(string f) { using (var h = Lire(f)) { if (h.IsInvalid) return Err(); using (var s = SHA256.Create()) using (var x = new FileStream(h, FileAccess.Read, 65536)) return BitConverter.ToString(s.ComputeHash(x)).Replace("-", "").ToLower(); } }
    /* Liste "empreinte  ./chemin" : chaque fichier est-il la, avec ce contenu ? */
    public static string Liste(string racine, string liste, string debut) {
        int bons = 0, faux = 0; string un = "";
        foreach (string l in File.ReadAllLines(liste, new UTF8Encoding(false))) {
            string c = l.Substring(66); if (!c.StartsWith(debut)) continue;
            string s = Somme(@"\\?\" + racine + "\\" + c.Substring(2).Replace('/', '\\')); if (s == l.Substring(0, 64)) bons++; else { faux++; un = c + " " + s; }
        }
        return bons + " " + faux + (faux > 0 ? " " + un : "");
    }
    /* Sans le cache de Windows : ecrit, puis relit par morceaux de tailles variees. */
    public static string Direct(string f, int taille, int morceau) {
        IntPtr p = VirtualAlloc(IntPtr.Zero, (IntPtr)morceau, 0x3000, 4); var b = new byte[taille]; new Random(taille).NextBytes(b); int n;
        using (var h = CreateFile(f, 0xC0000000, 3, IntPtr.Zero, 2, 0xA0000000, IntPtr.Zero)) {
            if (h.IsInvalid) return Err();
            for (int i = 0; i < taille; i += morceau) { Marshal.Copy(b, i, p, morceau); if (!WriteFile(h, p, morceau, out n, IntPtr.Zero) || n != morceau) return "ecriture, " + Err(); }
        }
        var r = new byte[morceau];
        using (var h = CreateFile(f, 0x80000000, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero))
            for (int i = 0; i < taille; i += morceau) { if (!ReadFile(h, p, morceau, out n, IntPtr.Zero) || n != morceau) return "lecture, " + Err(); Marshal.Copy(p, r, 0, morceau); for (int k = 0; k < morceau; k++) if (r[k] != b[i + k]) return "different a " + (i + k); }
        var t = File.ReadAllBytes(f); for (int i = 0; i < taille; i++) if (t[i] != b[i]) return "cache different a " + i;
        return "fait";
    }
}
'@
function Lister($d) { try { [IO.Directory]::GetFileSystemEntries("$d\").Count } catch { $e = $_.Exception; if ($e.InnerException) { $e = $e.InnerException }; "erreur $($e.HResult -band 0xffff)" } }
function Creer($f) { try { [IO.File]::WriteAllText($f, 'x'); 'ecrit' } catch { $e = $_.Exception; if ($e.InnerException) { $e = $e.InnerException }; "refuse $($e.HResult -band 0xffff)" } }
function Evenements($t) { Start-Sleep 2; @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 55; StartTime = $t } -ErrorAction SilentlyContinue).Count }
New-Item -ItemType Directory C:\essai | Out-Null
$w = Get-CimInstance Win32_OperatingSystem; Note "$($w.Caption) $($w.Version)"
function Installer {
    Import-Certificate "$Kit\essai.cer" -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    Import-Certificate "$Kit\essai.cer" -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
    verifier /volatile /flags 0x9BB /adddriver apfshfsd.sys | Out-Null
    $p = Start-Process "$Kit\ApfsHfs-setup.exe" '/S' -PassThru -Wait
    Voir 'installation silencieuse' { $p.ExitCode } 0
    if ((sc.exe query apfshfsd | Out-String) -notmatch 'RUNNING') { Note 'ARRET pilote non charge'; exit 1 }
}

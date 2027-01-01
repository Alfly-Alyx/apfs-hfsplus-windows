# TRIM pendant que des programmes ecrivent, sur un volume presque plein : aucune ecriture bloquee, aucun faux "disque plein", aucun bloc repris
# avant la fin de son TRIM. Puis disque retire en plein travail. A lancer avec un kit fait par ESSAI=1 : chaque tranche y dure 250 ms de plus.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.IO; using System.Text; using System.Collections.Generic; using System.Diagnostics; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Tr {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    static Dictionary<int, int> etat = new Dictionary<int, int>();          /* fichier -> graine */
    static Dictionary<int, int> sur = new Dictionary<int, int>();           /* valides avant le retrait */
    static volatile bool fin; static volatile string faute = ""; static int trims; static long octets;
    static byte[] Contenu(int graine, int n) { var b = new byte[n]; new Random(graine).NextBytes(b); return b; }
    static string Nom(string r, int i) { return r + "\\d" + i % 7 + "\\f" + i; }
    static string Dire(Exception x) { return x.GetType().Name + " " + (x.HResult & 0xffff) + " " + x.Message; }
    /* Remplit jusqu'a ne laisser que "reste" octets. */
    public static string Remplir(string r, int taille, long reste) {
        try { for (int k = 0; k < 7; k++) Directory.CreateDirectory(r + "\\d" + k);
            etat.Clear(); sur.Clear(); for (int i = 0; new DriveInfo(r).AvailableFreeSpace > reste + taille; i++) { File.WriteAllBytes(Nom(r, i), Contenu(i + 1, taille)); etat[i] = i + 1; } return "plein"; } catch (Exception x) { return Dire(x); }
    }
    static void Tous(string r) {
        using (var h = CreateFile(@"\\.\" + r, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) { faute = "TRIM : ouverture " + Marshal.GetLastWin32Error(); return; }
            while (!fin) { int n; var o = new byte[16]; if (!DeviceIoControl(h, 0x9A840, null, 0, o, 16, out n, IntPtr.Zero)) { if (!fin) faute = "TRIM : erreur " + Marshal.GetLastWin32Error(); return; } trims++; octets += BitConverter.ToInt64(o, 0); }
        }
    }
    /* Supprime puis remplace des fichiers, pendant que tout l'espace libre est signale sans arret. valider : vide chaque fichier. */
    public static string Travail(string r, int taille, int ms, bool valider) {
        var g = new Random(taille); var d = new List<double>(); int n = 0; fin = false; faute = ""; trims = 0; octets = 0;
        var t = new Thread(() => Tous(r)); t.Start(); var w = Stopwatch.StartNew(); string e = "";
        try {
            while (w.ElapsedMilliseconds < ms && faute == "") {
                int i = g.Next(etat.Count), s = g.Next(1 << 30); string f = Nom(r, i);
                etat[i] = 0; sur.Remove(i); File.Delete(f);
                var b = Contenu(s, taille); var c = Stopwatch.StartNew();
                using (var o = new FileStream(f, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.Read, 65536)) { o.Write(b, 0, b.Length); if (valider) o.Flush(true); }
                d.Add(c.Elapsed.TotalMilliseconds); etat[i] = s; if (valider) sur[i] = s; n++;
            }
        } catch (Exception x) { e = Dire(x); }
        fin = true; t.Join(); d.Sort();
        bilan = n + " remplacements ; mediane " + (n > 0 ? d[n / 2].ToString("0") : "-") + " ms, la plus longue " + (n > 0 ? d[n - 1].ToString("0") : "-") + " ms ; " + trims + " TRIM complets, " + (octets >> 20) + " Mo";
        mediane = n > 0 ? d[n / 2] : 1e9; return e != "" ? e : faute != "" ? faute : "fait";
    }
    public static string bilan; public static double mediane; public static int Trims { get { return trims; } }
    /* "bons faux" ; surs : seulement ceux valides avant le retrait. */
    public static string Relire(string r, int taille, bool surs) {
        int bons = 0, faux = 0; string un = "";
        foreach (var k in surs ? sur : etat) { if (k.Value == 0) continue; try { var a = File.ReadAllBytes(Nom(r, k.Key)); var b = Contenu(k.Value, taille); bool ok = a.Length == b.Length; for (int i = 0; ok && i < a.Length; i++) ok = a[i] == b[i]; if (ok) bons++; else { faux++; un = " ; contenu " + Nom(r, k.Key); } } catch (Exception x) { faux++; un = " ; " + Dire(x); } }
        return faux + (faux > 0 ? un : "") + (bons == 0 ? " ; aucun relu" : "");
    }
    public static int Surs { get { return sur.Count; } }
}
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs, string nom) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = nom, Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
. Poser
function Rebrancher($v, $p) { Disque $v 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 40 -and -not (Test-Path "${p}:\"); $i++) { Start-Sleep -Milliseconds 250 } }
function Sain($p) { for ($t = 0; $t -lt 8; $t++) { Lancer "$Kit\apfshfs-disk.exe" "${p}: /C" | Out-Null; if ($script:sortie -notmatch 'in use by a program') { break }; Start-Sleep 2 }; $script:code }
$n = 0
foreach ($fs in 'APFS', 'HFS+', 'HFS+ journaled') {
    $n++; $v = "tr$n"; $p = 'PQR'[$n - 1]; $r = "${p}:"; Note "== $fs"
    @("create vdisk file=C:\essai\$v.vhdx maximum=400 type=expandable", 'attach vdisk', 'create partition primary', "assign letter=$p") | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Voir 'formate' { [Fmt]::Faire((Get-ItemProperty "HKLM:\SOFTWARE\VolFormat\FileSystems\$fs").Library, "\??\$r", $fs, 'Trim') } 0
    Voir 'le disque connait TRIM' { [Cle]::Trim($r) } 'fait True'
    Voir 'volume presque plein' { [Tr]::Remplir($r, 1000000, 6000000) } 'plein'
    foreach ($t in 1000000, 30000) {
        if ($t -eq 30000) { Get-ChildItem $r\ -Recurse -File | Remove-Item -Force; Voir 'de nouveau plein, petits fichiers' { [Tr]::Remplir($r, 30000, 250000000) } 'plein' }
        Voir "fichiers de $t octets remplaces pendant le TRIM" { [Tr]::Travail($r, $t, 40000, $false) } 'fait'; Note "   $([Tr]::bilan)"
        Voir 'contenu' { [Tr]::Relire($r, $t, $false) } '0'
    }
    Voir 'petits fichiers : aucune attente de la fin du TRIM' { [Tr]::mediane -lt 100 }
    Voir 'le TRIM complet avance' { [Tr]::Trims -gt 0 }
    Disque $v 'detach vdisk' | Out-Null; Start-Sleep 1; Rebrancher $v $p
    Voir 'contenu apres debranchement' { [Tr]::Relire($r, 30000, $false) } '0'
    Voir 'volume sain' { Sain $p } 0
    Note '-- disque retire en plein travail'
    for ($k = 0; $k -lt 3; $k++) {
        $retrait = Start-Job { param($v) Start-Sleep 6; "select vdisk file=`"C:\essai\$v.vhdx`"", 'detach vdisk' | Set-Content "C:\essai\r.txt" -Encoding ascii; diskpart /s C:\essai\r.txt | Out-Null } -ArgumentList $v
        $e = [Tr]::Travail($r, 30000, 25000, $true); Note "   arret : $e ; $([Tr]::bilan)"; $retrait | Wait-Job | Remove-Job
        Start-Sleep 1; Rebrancher $v $p
        Voir "retrait $k : fichiers valides ($([Tr]::Surs))" { [Tr]::Relire($r, 30000, $true) } '0'
        Voir "retrait $k : volume sain" { Sain $p } 0
        Get-ChildItem $r\ -Recurse -File | Remove-Item -Force; [Tr]::Remplir($r, 30000, 300000000) | Out-Null
    }
    Disque $v 'detach vdisk' | Out-Null; Remove-Item "C:\essai\$v.vhdx"
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

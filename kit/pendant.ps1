# Fichier supprime, renomme, remplace, raccourci ou agrandi entre deux etapes de sa defragmentation ; puis tout a la fois pendant que la
# defragmentation, la compression en arriere-plan et le chiffrement d'un volume rempli avancent. APFS, HFS+ et HFS. Le volume doit rester sain et
# non signale, le contenu juste, et aucun bloc perdu ni pris deux fois.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.IO; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Pd {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool MoveFileEx(string de, string vers, uint f);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool DeleteFile(string f);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = Continuer; static bool Continuer(IntPtr c, uint p) { return true; }
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Formater(string dll, string vol, string fs) {
        Fn f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        Req r = new Req(); r.Flags = 1; r.Volume = vol; r.FileSystem = fs; r.Label = "Pendant"; r.Progress = Marshal.GetFunctionPointerForDelegate(oui); r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
    /* Octet p d'un fichier de cette graine : assez regulier pour se compresser, different partout. */
    public static byte[] Contenu(int n, int graine) { var b = new byte[n]; for (int p = 0; p < n; p++) b[p] = (byte)((p & 7) < 4 ? (p >> 12) * 31 + graine * 7 + (p & 7) : graine + (p >> 20)); return b; }
    public static string Egal(string f, byte[] a) { byte[] b; try { b = File.ReadAllBytes(f); } catch (Exception e) { return e.GetType().Name; } if (a.Length != b.Length) return "taille " + b.Length + " au lieu de " + a.Length; for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return "different a " + i; return "egal"; }
    public static byte[] Debut(byte[] a, int n) { var b = new byte[n]; Array.Copy(a, b, n); return b; }
    public static byte[] Joindre(byte[] a, byte[] c) { var b = new byte[a.Length + c.Length]; a.CopyTo(b, 0); c.CopyTo(b, a.Length); return b; }
    /* Le meme appel que apfshfs-disk X: /ENCRYPT, sans demander le mot de passe au clavier. */
    public static int Chiffrer(string d, string mot) {
        var t = Encoding.UTF8.GetBytes(mot); var b = new byte[104 + t.Length]; var g = new byte[96]; System.Security.Cryptography.RandomNumberGenerator.Create().GetBytes(g); int n;
        BitConverter.GetBytes(1).CopyTo(b, 0); BitConverter.GetBytes(t.Length).CopyTo(b, 4); g.CopyTo(b, 8); t.CopyTo(b, 104);
        using (var v = CreateFile(@"\\.\" + d, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(v, 0x9285C, b, b.Length, null, 0, out n, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error();
    }
    public static string Avance(string d) { var o = new byte[48]; int n; using (var v = CreateFile(d + "\\", 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) return DeviceIoControl(v, 0x92860, null, 0, o, 48, out n, IntPtr.Zero) ? BitConverter.ToInt32(o, 0) + " " + BitConverter.ToInt32(o, 4) + " " + BitConverter.ToInt64(o, 8) + " " + BitConverter.ToInt64(o, 16) + " " + BitConverter.ToInt32(o, 24).ToString("X") : "erreur " + Marshal.GetLastWin32Error(); }
    /* Deux fichiers ecrits tour a tour : des morceaux d'un mega. */
    public static void Meler(string f, string g, byte[] a, byte[] b) {
        for (int p = 0; p < a.Length; p += 1 << 20) {
            using (var s = new FileStream(f, FileMode.Append)) { s.Write(a, p, Math.Min(1 << 20, a.Length - p)); s.Flush(true); }
            using (var s = new FileStream(g, FileMode.Append)) { s.Write(b, p, Math.Min(1 << 20, b.Length - p)); s.Flush(true); }
        }
    }
    static SafeFileHandle h; static byte[] etat = new byte[24];
    public static string Ouvrir(string f) { if (h != null) h.Dispose(); etat = new byte[24]; h = CreateFile(f, 0x80, 7, IntPtr.Zero, 3, 0x02200000, IntPtr.Zero); return h.IsInvalid ? "erreur " + Marshal.GetLastWin32Error() : "ouvert"; }
    public static void Fermer() { if (h != null) h.Dispose(); h = null; }
    static string Demander() { int n; var o = new byte[24]; if (!DeviceIoControl(h, 0x92848, etat, 24, o, 24, out n, IntPtr.Zero)) return "erreur " + Marshal.GetLastWin32Error(); etat = o; return etat[20] != 0 ? "fini" : "en route"; }
    public static int Morceaux() { etat = new byte[24]; etat[20] = 2; string r = Demander(); int n = BitConverter.ToInt32(etat, 16); etat = new byte[24]; return r == "fini" ? n : -1; }
    public static string Etape() { return Demander(); }
    public static string Finir() { string r; int n = 0; do r = Demander(); while (r == "en route" && ++n < 1000); return r; }
    static string R(bool b) { return b ? "fait" : "erreur " + Marshal.GetLastWin32Error(); }
    public static string Bouger(string de, string vers, uint f) { return R(MoveFileEx(de, vers, f)); }
    public static string Effacer(string f) { return R(DeleteFile(f)); }
    public static void Taille(string f, long n) { using (var s = new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite | FileShare.Delete)) s.SetLength(n); }
    public static void Ecrire(string f, long ou, byte[] b) { using (var s = new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite | FileShare.Delete)) { s.Position = ou; s.Write(b, 0, b.Length); } }

    /* Suppressions, renommages, remplacements, raccourcissements, agrandissements et reecritures, au hasard, sur un fil a part. */
    static Thread fil; static volatile bool stop; static Dictionary<string, byte[]> m; static string faute; public static int Faits, Refus; static int[] detail = new int[7];
    public static void Partir(string dir, int graine, int max) { stop = false; faute = null; Faits = Refus = 0; detail = new int[7]; m = new Dictionary<string, byte[]>(); Directory.CreateDirectory(dir); fil = new Thread(delegate() { try { Remuer(dir, graine, max); } catch (Exception e) { faute = "arret : " + e; } }); fil.Start(); }
    public static string Arreter() { stop = true; fil.Join(); return faute ?? "sans faute"; }
    public static string Compte() { return Faits + " gestes (" + string.Join(" ", Array.ConvertAll(detail, delegate(int x) { return x.ToString(); })) + "), " + Refus + " refaits, " + (m == null ? 0 : m.Count) + " fichiers"; }
    public static string Controle() { int faux = 0; string un = ""; foreach (var k in m) { string r = Egal(k.Key, k.Value); if (r != "egal") { faux++; un = " " + k.Key + " : " + r; } } return faux + un; }
    /* Un outil qui tient le fichier un instant peut faire refuser le geste : le refaire. */
    delegate void Geste();
    static void Tenter(Geste g) { for (int t = 0; ; t++) try { g(); return; } catch (Exception) { if (t == 200) throw; Refus++; Thread.Sleep(50); } }
    static void Ou(string r) { if (r != "fait") throw new IOException(r); }
    static void Remuer(string dir, int graine, int max) {
        var r = new Random(graine); int n = 0;
        while (!stop) {
            var noms = new List<string>(m.Keys); int q = noms.Count < 8 ? 0 : noms.Count > 14 ? 1 : r.Next(7); string f = q == 0 ? dir + "\\f" + n++ : noms[r.Next(noms.Count)]; byte[] a = q == 0 ? null : m[f];
            if (q == 0) { a = Contenu(r.Next(1 << 20, max), r.Next(200)); string g = dir + "\\f" + n++; var b = Contenu(a.Length, r.Next(200)); Tenter(delegate { File.Delete(f); File.Delete(g); Meler(f, g, a, b); }); m[f] = a; m[g] = b; }
            if (q == 1) { Tenter(delegate { File.Delete(f); if (File.Exists(f)) throw new IOException("encore la"); }); m.Remove(f); }
            if (q == 2) { string g = dir + "\\f" + n++; Tenter(delegate { Ou(Bouger(f, g, 0)); }); m.Remove(f); m[g] = a; }
            if (q == 3) { string g = noms[r.Next(noms.Count)]; if (g != f) { Tenter(delegate { Ou(Bouger(f, g, 1)); }); m.Remove(f); m[g] = a; } }
            if (q == 4) { int l = r.Next(a.Length + 1); Tenter(delegate { Taille(f, l); }); Array.Resize(ref a, l); m[f] = a; }
            if (q == 5) { int l = a.Length; var plus = Contenu(r.Next(1, 3 << 20), r.Next(200)); Tenter(delegate { Ecrire(f, l, plus); }); Array.Resize(ref a, l + plus.Length); plus.CopyTo(a, l); m[f] = a; }
            if (q == 6 && a.Length > 0) { int p = r.Next(a.Length); var b = Contenu(Math.Min(a.Length - p, r.Next(1, 2 << 20)), r.Next(200)); Tenter(delegate { Ecrire(f, p, b); }); a = (byte[])a.Clone(); b.CopyTo(a, p); m[f] = a; }
            detail[q]++; Faits++;
            if (r.Next(4) == 0 && m.Count > 0) { noms = new List<string>(m.Keys); f = noms[r.Next(noms.Count)]; string e = null; for (int t = 0; t < 100; t++) { e = Egal(f, m[f]); if (e.IndexOf("Exception") < 0) break; Thread.Sleep(50); } if (e != "egal") { faute = f + " apres " + Faits + " gestes, dernier " + q + " : " + e; return; } }
        }
    }
}
'@
. Poser
[Cle]::Droit()
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $outil = "$Kit\apfshfs-disk.exe"
function Sain($quoi) {
    Write-VolumeCache $d[0]; Voir "$quoi : volume non signale" { [Cle]::Sale($d) } '0'
    Lancer $outil "$d /C"; Voir "$quoi : verification sans erreur" { $script:code } 0
}
$t0 = Get-Date
foreach ($p in @('P:', 'APFS'), @('Q:', 'HFS+'), @('R:', 'HFS')) {
    $d, $fs = $p; $n = "pd$($d[0])"; Note "== $fs sur $d, un geste entre deux etapes"
    @("create vdisk file=C:\essai\$n.vhdx maximum=470 type=expandable", 'attach vdisk', 'create partition primary size=450', "assign letter=$($d[0])") | Set-Content C:\essai\d.txt -Encoding ascii
    diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1; Voir "$fs, formater" { [Pd]::Formater($dll, "\??\$d", $fs) } 0; Start-Sleep 1
    $k = 0
    foreach ($geste in 'rien', 'supprimer', 'renommer', 'remplacer', 'raccourcir', 'raccourcir puis agrandir', 'vider puis reecrire', 'agrandir', 'ecrire au milieu') {
        foreach ($etapes in 1, 2) {
            $k++; $f = "$d\a$k"; $g = "$d\b$k"; $a = [Pd]::Contenu(30MB, $k); $b = [Pd]::Contenu(30MB, 100 + $k); [Pd]::Meler($f, $g, $a, $b); $q = "$fs, $geste apres $etapes etape(s)"
            $null = [Pd]::Ouvrir($f); $avant = [Pd]::Morceaux(); if ($avant -lt 2) { Voir "$q : fichier en morceaux" { $avant } 'plusieurs' }
            for ($i = 0; $i -lt $etapes; $i++) { $r = [Pd]::Etape() }; if ($r -ne 'en route') { Voir "$q : en route" { $r } 'en route' }
            $fin = 'fini|erreur 87'; $lu = $f
            switch ($geste) {
                'rien' { $fin = 'fini' }
                'supprimer' { $x = [Pd]::Effacer($f); $fin = 'erreur \d+'; $lu = $null }
                'renommer' { $x = [Pd]::Bouger($f, "$f.neuf", 0); $lu = "$f.neuf"; $fin = 'fini' }
                'remplacer' { $c = [Pd]::Contenu(5000000, 60 + $k); [IO.File]::WriteAllBytes("$f.autre", $c); $x = [Pd]::Bouger("$f.autre", $f, 1); if ($x -eq 'fait') { $a = $c; $fin = 'erreur \d+' } else { $x = "refuse, $x"; $fin = 'fini' } }
                'raccourcir' { [Pd]::Taille($f, 9000001); $a = [Pd]::Debut($a, 9000001) }
                'raccourcir puis agrandir' { [Pd]::Taille($f, 3000000); $c = [Pd]::Contenu(28000000, 70 + $k); [Pd]::Ecrire($f, 3000000, $c); $a = [Pd]::Joindre([Pd]::Debut($a, 3000000), $c) }
                'vider puis reecrire' { [Pd]::Taille($f, 0); $a = [Pd]::Contenu(30MB, 80 + $k); [Pd]::Ecrire($f, 0, $a) }
                'agrandir' { $c = [Pd]::Contenu(6000000, 90 + $k); [Pd]::Ecrire($f, $a.Length, $c); $a = [Pd]::Joindre($a, $c) }
                'ecrire au milieu' { $c = [Pd]::Contenu(20000000, 95 + $k); [Pd]::Ecrire($f, 5000000, $c); $c.CopyTo($a, 5000000) }
            }
            $r = [Pd]::Finir(); if ($geste -in 'supprimer', 'renommer', 'remplacer') { Note "   $geste : $x ; suite : $r" } else { Note "   suite : $r" }
            # 112 : la place choisie a ete prise entre deux etapes. Permis, le fichier reste tel quel ; le contenu est verifie ensuite.
            Voir "$q : suite" { $r -match "^($fin|erreur 112)$" }; [Pd]::Fermer()
            # Ce qui a ete rendu a tort serait repris par ces fichiers, et le contenu changerait.
            $plein = "$d\plein"; $j = 0; try { while ($true) { [IO.File]::WriteAllBytes("$plein$j", [byte[]]::new(20MB)); $j++ } } catch { }
            Write-VolumeCache $d[0]
            if ($lu) { Voir "$q : contenu" { [Pd]::Egal($lu, $a) } 'egal' } else { Voir "$q : supprime" { Test-Path $f } $false }
            Voir "$q : voisin" { [Pd]::Egal($g, $b) } 'egal'
            Remove-Item "$plein*" -Force; Sain $q
            Remove-Item "$d\a$k*", $g -Force
        }
    }
    Note "== $fs sur $d, tout a la fois"
    [IO.Directory]::CreateDirectory("$d\remue") | Out-Null; if ($fs -ne 'HFS') { compact.exe /c /q "$d\remue" | Out-Null; Note "   dossier compresse : $([bool]([int][IO.File]::GetAttributes("$d\remue") -band 2048))" }
    [Pd]::Partir("$d\remue", $k, 12MB); $m = [Diagnostics.Stopwatch]::StartNew(); $tours = 0; $codes = @()
    while ($m.Elapsed.TotalSeconds -lt 75) {
        if ($fs -eq 'APFS' -and $tours -eq 8) { Voir 'APFS, chiffrer en route' { [Pd]::Chiffrer($d, 'essai-seulement') } 0 }
        $s = Start-Process $outil "$d /D" -NoNewWindow -PassThru -Wait -RedirectStandardOutput C:\essai\s.txt -RedirectStandardError C:\essai\s.err; $tours++; $codes += $s.ExitCode
        if ($s.ExitCode) { Get-Content C:\essai\s.err, C:\essai\s.txt | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ } | Select-Object -First 5 | ForEach-Object { Note "   $_" } }
    }
    $r = [Pd]::Arreter(); Note "   $tours defragmentations pendant $([Pd]::Compte())"
    Voir "$fs, gestes sans faute" { $r } 'sans faute'; Voir "$fs, defragmentations reussies" { "$($codes | Sort-Object -Unique)" } '0'
    Voir "$fs, contenu ensuite" { [Pd]::Controle() } '0'
    if ($fs -eq 'APFS') { Note "   chiffrement : $([Pd]::Avance($d))"; for ($i = 0; $i -lt 180 -and [Pd]::Avance($d) -notmatch '^0 '; $i++) { Start-Sleep 1 }; Voir 'APFS, chiffrement fini' { [Pd]::Avance($d) -match '^0 ' }; Voir 'APFS, contenu chiffre' { [Pd]::Controle() } '0' }
    Sain "$fs, tout a la fois"
    Disque $n 'detach vdisk' | Out-Null; Disque $n 'attach vdisk' | Out-Null; Start-Sleep 3
    if ($fs -eq 'APFS') { Voir 'APFS, ouvert par le mot de passe' { [Cle]::Ouvrir("$d\", 'essai-seulement') } 'fait' }
    Voir "$fs, relu apres rebranchement" { [Pd]::Controle() } '0'
    Remove-Item "$d\remue" -Recurse -Force; Sain "$fs, dossier supprime"
    Disque $n 'detach vdisk' | Out-Null
}
Voir 'aucun evenement 55' { Evenements $t0 } 0
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

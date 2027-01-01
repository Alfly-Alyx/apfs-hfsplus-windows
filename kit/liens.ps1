# Liens symboliques et jonctions a chemin court, long, accentue, jusqu'a la limite de macOS (1 023 octets) : faits par Windows, relus apres
# debranchement, suivis jusqu'au fichier. Les disques reviennent dans le journal, pour etre relus par macOS (tests/mac/relire.sh).
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.IO; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Ln {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateDirectory(string n, IntPtr a);
    static readonly int[] tailles = { 1, 2, 30, 58, 59, 60, 61, 62, 63, 64, 100, 126, 127, 128, 129, 254, 255, 256, 257, 510, 511, 512, 513, 514, 767, 1000, 1019, 1020, 1021, 1022, 1023 };
    static string Err() { return "erreur " + Marshal.GetLastWin32Error(); }
    /* Cible d'exactement n octets en UTF-8. genre 0 : lien relatif, 1 : lien ailleurs, 2 : jonction (dont une barre finale). */
    static string Cible(int n, bool accents, int genre) {
        var t = new StringBuilder(genre > 0 ? @"\??\C:\" : ""); int b = t.Length, part = 0; if (genre == 2) n--;
        while (b < n) {
            if (part >= 40 && n - b > 1) { t.Append('\\'); b++; part = 0; }
            else if (accents && b % 3 == 0 && n - b >= 5) { t.Append("\uD83D\uDE00"); b += 4; part += 4; }
            else if (accents && n - b >= 2) { t.Append('\u00E9'); b += 2; part += 2; }
            else { t.Append('a'); b++; part++; }
        }
        return genre == 2 ? t.Append('\\').ToString() : t.ToString();
    }
    static string Poser(string f, string cible, int genre) {
        byte[] s = Encoding.Unicode.GetBytes(cible); int tete = genre == 2 ? 16 : 20; var b = new byte[tete + 2 * s.Length + 4];
        BitConverter.GetBytes(genre == 2 ? 0xA0000003u : 0xA000000Cu).CopyTo(b, 0); BitConverter.GetBytes((ushort)(b.Length - 8)).CopyTo(b, 4);
        BitConverter.GetBytes((ushort)s.Length).CopyTo(b, 10); BitConverter.GetBytes((ushort)(s.Length + 2)).CopyTo(b, 12); BitConverter.GetBytes((ushort)s.Length).CopyTo(b, 14);
        if (genre == 0) b[16] = 1;
        s.CopyTo(b, tete); s.CopyTo(b, tete + s.Length + 2);
        if (genre == 2 && !CreateDirectory(f, IntPtr.Zero)) return "dossier, " + Err();
        using (var h = CreateFile(f, 0xC0000000, 7, IntPtr.Zero, genre == 2 ? 3u : 1u, 0x02200000, IntPtr.Zero)) { int n; if (h.IsInvalid) return "ouverture, " + Err(); return DeviceIoControl(h, 0x900A4, b, b.Length, null, 0, out n, IntPtr.Zero) ? "fait" : Err(); }
    }
    static string Lire(string f, int genre) {
        var o = new byte[16384]; int n;
        using (var h = CreateFile(f, 0x80, 7, IntPtr.Zero, 3, 0x02200000, IntPtr.Zero)) { if (h.IsInvalid) return "ouverture, " + Err(); if (!DeviceIoControl(h, 0x900A8, null, 0, o, o.Length, out n, IntPtr.Zero)) return Err(); }
        if (BitConverter.ToUInt32(o, 0) != (genre == 2 ? 0xA0000003u : 0xA000000Cu)) return "etiquette fausse"; if (genre < 2 && o[16] != (genre == 0 ? 1 : 0)) return "genre faux";
        return Encoding.Unicode.GetString(o, (genre == 2 ? 16 : 20) + BitConverter.ToUInt16(o, 8), BitConverter.ToUInt16(o, 10));
    }
    /* Ce que macOS doit lire. */
    static string Texte(string c, int genre) { c = c.Replace('\\', '/'); return genre == 0 ? c : (genre == 1 ? @"\\?\" : @"\??\") + c.Substring(4); }
    /* "bons faux" ; liste : chaque lien et son texte, pour macOS. */
    public static string Tous(string dossier, bool creer, string liste) {
        int bons = 0, faux = 0; string un = ""; var l = new StringBuilder();
        for (int g = 0; g < 3; g++) for (int a = 0; a < 2; a++) foreach (int n in tailles) {
            if (g > 0 && n < 30) continue;
            string nom = "rlj"[g] + "" + a + "-" + n, c = Cible(n, a == 1, g), f = dossier + "\\" + nom, e = creer ? Poser(f, c, g) : "fait", lu = e == "fait" ? Lire(f, g) : e;
            if (lu.TrimEnd('\\') == c.TrimEnd('\\') && Encoding.UTF8.GetByteCount(c) == n) bons++; else { faux++; if (un.Length < 400) un += " ; " + nom + " " + lu.Length + " " + lu.Substring(0, Math.Min(40, lu.Length)); }
            l.Append("liens longs/" + nom + "\t" + Texte(c, g) + "\n");
        }
        if (!string.IsNullOrEmpty(liste)) File.WriteAllText(liste, l.ToString(), new UTF8Encoding(false)); return bons + " " + faux + un;
    }
    public static string Trop(string f) { string e = Poser(f, Cible(1024, false, 0), 0); File.Delete(f); return e; }
    /* Un fichier au bout d'un chemin de "octets" octets ou presque, et les liens qui y menent. */
    public static string Suivi(string r, int octets, bool accents, bool creer) {
        string nom = (accents ? "\u00E9t\u00E9 " : "loin ") + octets, rel = nom, u = @"\\?\" + r; int i = 0;
        while (Encoding.UTF8.GetByteCount(rel) + 62 < octets) rel += "\\" + (accents ? new string('\u00E9', 28) : new string('d', 56)) + (i++).ToString("00");
        string f = rel + "\\f.txt", ls = u + "\\vers " + nom, lj = u + "\\jonction " + nom;
        if (creer) {
            string p = u; foreach (string m in rel.Split('\\')) { p += "\\" + m; if (!CreateDirectory(p, IntPtr.Zero)) return "dossier, " + Err(); }
            using (var h = CreateFile(u + "\\" + f, 0x40000000, 0, IntPtr.Zero, 1, 0x80, IntPtr.Zero)) { if (h.IsInvalid) return Err(); using (var s = new FileStream(h, FileAccess.Write)) s.Write(Encoding.ASCII.GetBytes(nom.Length + " trouve"), 0, 8); }
            string e = Poser(ls, f, 0); if (e != "fait") return "lien, " + e; e = Poser(lj, @"\??\" + r + "\\" + rel, 2); if (e != "fait") return "jonction, " + e;
        }
        foreach (string c in new[] { ls, lj + "\\f.txt" }) using (var h = CreateFile(c, 0x80000000, 7, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) return c.Substring(4, 14) + ", " + Err(); var b = new byte[8]; using (var s = new FileStream(h, FileAccess.Read)) if (s.Read(b, 0, 8) != 8 || Encoding.ASCII.GetString(b) != (nom.Length + " trouve").Substring(0, 8)) return "contenu faux";
        }
        return "suivi";
    }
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
$n = 0; $rendre = @()
foreach ($fs in 'APFS', 'HFS+', 'HFS+ journaled') {
    $n++; $v = "li$n"; $p = 'PQR'[$n - 1]; Note "== $fs"
    @("create vdisk file=C:\essai\$v.vhdx maximum=200 type=expandable", 'attach vdisk', 'create partition primary', "assign letter=$p") | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Voir 'formate' { [Fmt]::Faire((Get-ItemProperty "HKLM:\SOFTWARE\VolFormat\FileSystems\$fs").Library, "\??\${p}:", $fs, 'Liens') } 0
    New-Item -ItemType Directory "${p}:\liens longs" | Out-Null
    Voir '178 liens, chemins de 1 a 1 023 octets : faits et relus' { [Ln]::Tous("${p}:\liens longs", $true, "C:\essai\$v.liens") } '178 0'
    Voir '1 024 octets : refuse' { [Ln]::Trop("${p}:\liens longs\trop") -match '^erreur' }
    foreach ($o in 200, 500, 900) { foreach ($a in $false, $true) { Voir "chemin reel de $o octets, accents $a" { [Ln]::Suivi("${p}:", $o, $a, $true) } 'suivi' } }
    cmd /c "mklink ""${p}:\par mklink"" ""loin 200""" 2>&1 | Out-Null
    Disque $v 'detach vdisk' | Out-Null; Start-Sleep 1; Disque $v 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 40 -and -not (Test-Path "${p}:\"); $i++) { Start-Sleep -Milliseconds 250 }
    Voir 'apres debranchement : tous relus' { [Ln]::Tous("${p}:\liens longs", $false, $null) } '178 0'
    foreach ($o in 200, 500, 900) { foreach ($a in $false, $true) { Voir "apres debranchement : chemin reel de $o octets, accents $a" { [Ln]::Suivi("${p}:", $o, $a, $false) } 'suivi' } }
    Voir 'lien fait par mklink' { (Get-Item -LiteralPath "${p}:\par mklink" -Force).Target } 'loin 200'
    Voir 'volume sain' { Lancer "$Kit\apfshfs-disk.exe" "${p}: /C" | Out-Null; $script:code } 0
    Disque $v 'detach vdisk' | Out-Null; $rendre += "$v.vhdx", "$v.liens"
}
Set-Location C:\essai; tar -czf retour.tgz @rendre
'<<<DISQUE'; [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\essai\retour.tgz'), 'InsertLineBreaks'); 'DISQUE>>>'
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

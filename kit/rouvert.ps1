# Fichier ecrit par un partage de Windows, ferme, puis rouvert aussitot, par le partage et en local : memes octets. Puis relu apres un debranchement.
# Demande apres un defaut vu par le projet ExtFS for Windows. NTFS comme repere ; client et serveur sont la meme machine.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("`nAdd-Type @'") + 12; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.Threading; using System.Collections.Generic; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Ro {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long o, out long p, uint m);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    static byte[] Suite(int g, int n) { var b = new byte[n]; new Random(g).NextBytes(b); return b; }
    /* Premier octet faux, ou rien. */
    static string Lire(string f, byte[] b, uint drapeaux) {
        try {
            byte[] t = new byte[b.Length + 1]; int lu = 0, n;
            using (var h = CreateFile(f, 0x80000000, 7, IntPtr.Zero, 3, drapeaux, IntPtr.Zero)) { if (h.IsInvalid) return "ouvrir, erreur " + Marshal.GetLastWin32Error(); using (var s = new FileStream(h, FileAccess.Read, 1)) while (lu < t.Length && (n = s.Read(t, lu, Math.Min(262144, t.Length - lu))) > 0) lu += n; }
            if (lu != b.Length) return "taille " + lu + " au lieu de " + b.Length; for (int i = 0; i < lu; i++) if (t[i] != b[i]) { int j = i; while (j < lu && t[j] != b[j]) j++; return "faux de " + i + " a " + j + (t[i] == 0 ? " (zeros)" : ""); } return null;
        } catch (Exception e) { return e.GetType().Name + " " + (e.HResult & 0xffff); }
    }
    static readonly int[] Morceaux = { 65536, 1048576, 4096, 81920, 15728640, 524288 };
    static Dictionary<string, int[]> faits = new Dictionary<string, int[]>();
    /* facon 0 : par le partage, dans l'ordre ; 1 : taille annoncee d'abord, comme l'Explorateur ; 2 : deux acces a la fois, morceaux croises ; 3 : reecrit sur un fichier plus long ; 4 : CopyFile. */
    public static string Tour(string partage, string local, int g) {
        int n = g % 3 == 0 ? 15728640 : 15000000 + g * 7919 % 800000, m = Morceaux[g % 6], facon = g % 5; var b = Suite(g, n); string nom = "\\f" + g % 12, r = partage + nom; faits[local + nom] = new int[] { g, n };
        try {
            if (facon == 4) { string t = Path.GetTempPath() + "ro.bin"; File.WriteAllBytes(t, b); File.Copy(t, r, true); }
            else if (facon == 2) {
                File.Delete(r); Exception mal = null; var l = new List<Thread>();
                for (int k = 0; k < 2; k++) { int moi = k; var x = new Thread(delegate() { try { using (var s = new FileStream(r, FileMode.OpenOrCreate, FileAccess.Write, FileShare.ReadWrite, 1)) for (int o = moi * m; o < n; o += 2 * m) { s.Position = o; s.Write(b, o, Math.Min(m, n - o)); } } catch (Exception e) { mal = e; } }); x.Start(); l.Add(x); }
                foreach (var x in l) x.Join(); if (mal != null) throw mal;
            } else {
                if (facon == 3) { File.Delete(r); File.WriteAllBytes(r, Suite(-g, n + 500000)); }
                using (var s = new FileStream(r, FileMode.Create, FileAccess.Write, FileShare.Read, 1)) { if (facon == 1) s.SetLength(n); for (int o = 0; o < n; o += m) s.Write(b, o, Math.Min(m, n - o)); }
            }
        } catch (Exception e) { return "ecrire, facon " + facon + " : " + e.GetType().Name + " " + (e.HResult & 0xffff) + " ; "; }
        string q = "", v; bool dabord = g % 2 == 0;
        for (int i = 0; i < 2; i++) { bool loin = (i == 0) == dabord; v = Lire(loin ? r : local + nom, b, 0); if (v != null) q += "facon " + facon + ", morceaux " + m + (loin ? ", par le partage : " : ", en local : ") + v + " ; "; }
        if (g % 4 == 0) { v = Lire(r, b, 0x20000000); if (v != null && v.IndexOf("erreur") < 0 && v.IndexOf("87") < 0) q += "sans cache : " + v + " ; "; } return q;
    }
    /* Lecture partielle sans cache (fin de fichier comprise) pendant que les donnees sont encore dans le cache, puis relecture complete des deux facons (defaut vu par ExtFS). */
    public static string Partiel(string d, int g) {
        string f = d + "\\p" + g % 6, q = ""; int n = 200000 + g * 104729 % 9000000; var b = Suite(g, n); var x = new Random(g); faits[f] = new int[] { g, n };
        try {
            using (var s = new FileStream(f, FileMode.Create, FileAccess.Write, FileShare.ReadWrite, 1)) {
                s.Write(b, 0, n); if (g % 2 == 0) s.Close();
                using (var h = CreateFile(f, 0x80000000, 7, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) { if (h.IsInvalid) return "ouvrir sans cache, erreur " + Marshal.GetLastWin32Error() + " ; ";
                    for (int i = 0; i < 12; i++) {
                        long o = i % 4 == 3 ? (long)(n - 1) / 4096 * 4096 : x.Next(n) / 4096 * 4096L; int l = (1 + x.Next(40)) * 4096, lu, j = 0; IntPtr brut = Marshal.AllocHGlobal(l + 4096), m = (IntPtr)(((long)brut + 4095) & ~4095L);
                        try { for (int k = 0; k < l; k++) Marshal.WriteByte(m, k, 0xCC); long ou; if (!SetFilePointerEx(h, o, out ou, 0) || !ReadFile(h, m, l, out lu, IntPtr.Zero)) { q += "lire a " + o + ", erreur " + Marshal.GetLastWin32Error() + " ; "; continue; }
                            var t = new byte[lu]; Marshal.Copy(m, t, 0, lu); if (lu != Math.Min(l, n - o)) q += "a " + o + " : " + lu + " octets lus ; "; else { while (j < lu && t[j] == b[o + j]) j++; if (j < lu) q += "a " + o + " : faux a " + j + " ; "; } } finally { Marshal.FreeHGlobal(brut); }
                        if (i % 5 == 4) { string w = Lire(f, b, 0); if (w != null) q += "relu apres " + o + " : " + w + " ; "; }
                    }
                }
            }
            string v = Lire(f, b, 0); if (v != null) q += "relu : " + v + " ; "; v = Lire(f, b, 0x80000000 | 0); if (v != null) q += "relu (ecriture immediate) : " + v + " ; ";
        } catch (Exception e) { q += e.GetType().Name + " " + (e.HResult & 0xffff) + " ; "; } return q;
    }
    public static string Encore() { string q = ""; foreach (var k in faits) { string v = Lire(k.Key, Suite(k.Value[0], k.Value[1]), 0); if (v != null) q += k.Key + " " + v + " ; "; } return faits.Count + " relus" + (q == "" ? "" : " : " + q); }
}
'@
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; Start-Service LanmanServer, LanmanWorkstation -ErrorAction SilentlyContinue; $moi = if ($env:USERNAME -like '*$') { 'NT AUTHORITY\SYSTEM' } else { "$env:COMPUTERNAME\$env:USERNAME" }
$formats = @('N', 'NTFS'), @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS+'), @('T', 'HFS')
@('create vdisk file=C:\essai\r.vhdx maximum=1700 type=expandable', 'attach vdisk', 'convert gpt') + ($formats | ForEach-Object { 'create partition primary size=300'; "assign letter=$($_[0])" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2; Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
foreach ($c in $formats) {
    $l, $f = $c; $d = "${l}:"; Note "== $f"; if ($f -ne 'NTFS') { Voir "$f formate" { [Fu]::Formater($dll, "\??\$d", $f) } 0 }
    New-SmbShare -Name "r$l" -Path "$d\" -FullAccess $moi | Out-Null; $mal = 0; $dit = ''
    for ($g = 1; $g -le 90; $g++) { $x = [Ro]::Tour("\\localhost\r$l", $d, $g + 1000 * [int][char]$l); if ($x) { $mal++; if ($mal -le 6) { Note "   tour $g : $x" } } }
    Voir "$f : 90 fichiers de 15 Mo ecrits par le partage, fermes, rouverts aussitot : tous exacts" { $mal } 0
    $mal = 0; for ($g = 1; $g -le 60; $g++) { $x = [Ro]::Partiel($d, $g); if ($x) { $mal++; if ($mal -le 6) { Note "   partiel $g : $x" } } }
    Voir "$f : lecture partielle sans cache, puis relecture complete, 60 fichiers : tous exacts" { $mal } 0
}
Get-SmbShare | Where-Object Name -match '^r[NPQST]$' | Remove-SmbShare -Force
Disque 'r' 'detach vdisk' | Out-Null; Start-Sleep 2; Disque 'r' 'attach vdisk' | Out-Null; Start-Sleep 5
Voir 'apres un debranchement, tous exacts' { [Ro]::Encore() } '90 relus'
foreach ($c in $formats[1..4]) { Lancer "$Kit\apfshfs-disk.exe" "$($c[0]): /C"; Voir "$($c[1]) : volume sain" { $script:code } 0 }
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

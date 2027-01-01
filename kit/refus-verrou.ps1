# Le disque refuse d'ecrire au moment ou un programme verrouille le volume, demande son ejection, ou lit un fichier sans cache (kit ESSAI, valeur Page du
# service : ce que repond toute ecriture de page). Ce qui n'est pas ecrit doit rester dans le cache et la demande doit etre refusee, puis reussir des que le
# disque ecrit de nouveau, sans rien perdre. Constats des projets FATX et XFS for Windows.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
foreach ($k in 'ras-bord', 'faim') { $source = [IO.File]::ReadAllText("$Kit\$k.ps1"); $a = $source.IndexOf("`nAdd-Type @'") + 12; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a) }
Add-Type @'
using System; using System.IO; using System.IO.MemoryMappedFiles; using System.Text; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32; using Microsoft.Win32.SafeHandles;
public static class Vr {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    [DllImport("cfgmgr32", CharSet = CharSet.Unicode)] static extern int CM_Locate_DevNodeW(out uint d, string id, uint f);
    [DllImport("cfgmgr32", CharSet = CharSet.Unicode)] static extern int CM_Query_And_Remove_SubTreeW(uint d, out int veto, StringBuilder nom, int l, uint f);
    public static void Page(uint v) { Registry.SetValue("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Services\\apfshfsd", "Page", unchecked((int)v), RegistryValueKind.DWord); Thread.Sleep(400); }
    /* fois : combien de tentatives, 250 ms entre elles. La fermeture rend le verrou. */
    public static string Verrou(string d, int fois) {
        using (var h = CreateFile("\\\\.\\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); int n, e = 0;
            for (int i = 0; i < fois; i++) { if (DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero)) return "accorde"; e = Marshal.GetLastWin32Error(); if (i + 1 < fois) Thread.Sleep(250); }
            return "refuse " + e;
        }
    }
    public static string Retrait(string id) { uint d; int v, r = CM_Locate_DevNodeW(out d, id, 0); if (r != 0) return "introuvable " + r; var s = new StringBuilder(300); r = CM_Query_And_Remove_SubTreeW(d, out v, s, 300, 3); return r == 0 ? "accorde" : "refuse " + r + " " + v + " " + s; }
    static FileStream ouvert; static byte[] neuf;
    public static void Ancien(string f) { File.WriteAllBytes(f, new byte[65536]); using (var s = new FileStream(f, FileMode.Open, FileAccess.Write)) s.Flush(true); }
    public static void Nouveau(string f) { neuf = new byte[65536]; new Random(5).NextBytes(neuf); ouvert = new FileStream(f, FileMode.Open, FileAccess.Write, FileShare.ReadWrite, 1); ouvert.Write(neuf, 0, neuf.Length); }
    public static void Finir() { ouvert.Dispose(); }
    /* Nouveaux fichiers pendant le refus : combien acceptes, et ou le premier refus s'est produit. */
    public static string Tenter(string r, int n) {
        int ok = 0; string dit = "";
        for (int i = 0; i < n; i++) { string etape = "creation"; try { using (var s = new FileStream(r + i, FileMode.Create, FileAccess.ReadWrite, FileShare.ReadWrite, 1)) { etape = "ecriture"; s.Write(new byte[3000 + i * 1500], 0, 3000 + i * 1500); etape = "fermeture"; } ok++; } catch (Exception e) { if (dit == "") dit = ", fichier " + i + ", " + etape + " : " + (e.HResult & 0xffff); } }
        return ok + " acceptes sur " + n + dit;
    }
    /* Projection : toutes les pages changees, puis envoyees au disque pendant le refus. */
    static byte[] vue = new byte[300000];
    public static string Projeter(string f) {
        new Random(9).NextBytes(vue); File.WriteAllBytes(f, new byte[vue.Length]); using (var s = new FileStream(f, FileMode.Open, FileAccess.Write)) s.Flush(true);
        string dit = "sans erreur"; var m = MemoryMappedFile.CreateFromFile(f, FileMode.Open); var v = m.CreateViewAccessor(0, vue.Length); v.WriteArray(0, vue, 0, vue.Length); Page(0xE0000185);
        try { v.Flush(); } catch (Exception e) { dit = "erreur " + (e.HResult & 0xffff); } try { v.Dispose(); } catch (Exception) { } try { m.Dispose(); } catch (Exception) { } return dit;
    }
    public static string Vider(string f) { try { using (var s = new FileStream(f, FileMode.Open, FileAccess.ReadWrite)) s.Flush(true); return "reussi"; } catch (Exception e) { return "erreur " + (e.HResult & 0xffff); } }
    public static int Fausses(string f) { var b = File.ReadAllBytes(f); int n = 0; for (int i = 0; i < vue.Length; i += 4096) if (b.Length != vue.Length || b[i] != vue[i] || b[i + 1] != vue[i + 1]) n++; return n; }
    public static string Entier(string f) { var b = File.ReadAllBytes(f); if (b.Length != neuf.Length) return "taille " + b.Length; for (int i = 0; i < b.Length; i++) if (b[i] != neuf[i]) return "ancien contenu a " + i; return "nouveau contenu"; }
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    /* Une page sans cache sur la premiere, encore dans le cache : refusee si le vidage l'est, sinon l'ancienne page l'effacerait plus tard. */
    public static string EcrireSansCache(string f) {
        using (var h = CreateFile(f, 0x40000000, 7, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) {
            if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); IntPtr brut = Marshal.AllocHGlobal(8192), p = (IntPtr)(((long)brut + 4095) & ~4095L); int n;
            try { for (int i = 0; i < 4096; i++) Marshal.WriteByte(p, i, 0x5A); if (!WriteFile(h, p, 4096, out n, IntPtr.Zero)) return "erreur"; for (int i = 0; i < 4096; i++) neuf[i] = 0x5A; return "ecrit"; } finally { Marshal.FreeHGlobal(brut); }
        }
    }
    public static string SansCache(string f) {
        using (var h = CreateFile(f, 0x80000000, 7, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) {
            if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); IntPtr brut = Marshal.AllocHGlobal(69632), p = (IntPtr)(((long)brut + 4095) & ~4095L); int n;
            try { if (!ReadFile(h, p, 65536, out n, IntPtr.Zero)) return "erreur"; var t = new byte[n]; Marshal.Copy(p, t, 0, n); for (int i = 0; i < n; i++) if (t[i] != neuf[i]) return "ancien contenu a " + i; return n == 65536 ? "nouveau contenu" : n + " octets"; } finally { Marshal.FreeHGlobal(brut); }
        }
    }
}
'@
. Poser
New-Item HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -Force | Out-Null
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $tous = @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS+'), @('T', 'HFS')
@('create vdisk file=C:\essai\f.vhdx maximum=900 type=expandable', 'attach vdisk', 'convert gpt') + @($tous | ForEach-Object { 'create partition primary size=200', "assign letter=$($_[0])" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
foreach ($c in $tous) { Voir "$($c[1]) formate" { [Ras]::Formater($dll, "\??\$($c[0]):", $c[1]) } 0 }
function Attacher { Disque 'f' 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 60 -and @($tous | Where-Object { -not (Test-Path "$($_[0]):\") }).Count; $i++) { Start-Sleep -Milliseconds 500 }; Start-Sleep 1 }
function Rebrancher { Disque 'f' 'detach vdisk' | Out-Null; Start-Sleep 1; Attacher }
function Identite { (Get-CimInstance Win32_DiskDrive | Where-Object Model -match 'Virtual Disk' | Select-Object -First 1).PNPDeviceID }
$refus = [uint32]3758096773       # E0000185 : IO_DEVICE_ERROR, rendu a Windows tout de suite
foreach ($c in $tous) {
    $l, $f = $c; $d = "${l}:"
    foreach ($geste in 'verrouillage', 'ejection') {
        for ($t = 1; $t -le 3; $t++) {
            $nom = "$f, $geste pendant un refus, tour $t"; [Faim]::Debut(); $null = [Faim]::Ecrire("$d\$geste$t", 30); [Vr]::Page($refus); $neufs = [Vr]::Tenter("$d\$geste$t\neuf", 8); [Faim]::Fermer()
            $r = if ($geste -eq 'ejection') { [Vr]::Retrait((Identite)) } else { [Vr]::Verrou($d, 1) }
            [Vr]::Page(0); Note "   $nom : $r ; nouveaux fichiers pendant le refus : $neufs"; if ($geste -eq 'ejection' -and $r -eq 'accorde') { Rebrancher }
            $x = [Faim]::Relire(); Voir "$nom : refuse, rien de perdu en memoire" { "$($r -split ' ' | Select-Object -First 1), $x" } 'refuse, 0'
            Start-Sleep 6; Voir "$nom : le disque ecrit de nouveau, le verrou est accorde" { [Vr]::Verrou($d, 40) } 'accorde'
            Rebrancher; Voir "$nom : tout est sur le disque" { [Faim]::Relire() } '0'
        }
    }
    # Ecrit juste avant le refus ; la validation de deux secondes peut passer entre les deux : recommencer alors.
    for ($i = 0; $i -lt 6; $i++) { [Vr]::Ancien("$d\n"); [Vr]::Nouveau("$d\n"); [Vr]::Page($refus); $r = [Vr]::SansCache("$d\n"); if ($r -eq 'erreur' -or $i -eq 5) { break }; [Vr]::Page(0); [Vr]::Finir() }
    $w = [Vr]::EcrireSansCache("$d\n"); [Vr]::Page(0); Voir "$f, lecture sans cache pendant un refus : l'erreur est rendue" { $r } 'erreur'
    Voir "$f, lecture sans cache ensuite" { [Vr]::SansCache("$d\n") } 'nouveau contenu'; Voir "$f, ecriture sans cache pendant un refus : l'erreur est rendue" { $w } 'erreur'
    Voir "$f, ecriture sans cache ensuite, puis relecture" { "$([Vr]::EcrireSansCache("$d\n")), $([Vr]::SansCache("$d\n"))" } 'ecrit, nouveau contenu'; [Vr]::Finir()
    # Constat de ReiserFS : Windows a essaye lui-meme d'ecrire ces pages, a ete refuse, et pourrait les oublier puis repondre "vide". Huit secondes de
    # refus sans rien demander, puis un acces sans cache a une partie du fichier : son vidage partiel et sa purge ne doivent rien jeter.
    foreach ($suite in 'lecture', 'ecriture', 'vidage') {
        [Vr]::Ancien("$d\o"); [Vr]::Nouveau("$d\o"); [Vr]::Page($refus); Start-Sleep 8; [Vr]::Page(0)
        $r = switch ($suite) { 'lecture' { [Vr]::SansCache("$d\o") } 'ecriture' { [Vr]::EcrireSansCache("$d\o") } 'vidage' { [Vr]::Vider("$d\o") } }; [Vr]::Finir()
        $x = [Vr]::Entier("$d\o"); Rebrancher; Voir "$f, pages refusees a Windows, puis $suite ($r) : rien de perdu" { "$x, $([Vr]::Entier("$d\o"))" } 'nouveau contenu, nouveau contenu'
    }
    $r = [Vr]::Projeter("$d\p"); Start-Sleep 3; $r2 = [Vr]::Vider("$d\p"); [Vr]::Page(0); $r3 = [Vr]::Vider("$d\p"); Note "   $f, projection : envoi pendant le refus $r, vidage pendant le refus $r2, vidage ensuite $r3"
    Voir "$f, projection refusee : le vidage ne dit pas reussi" { $r2 -ne 'reussi' }; $x = [Vr]::Fausses("$d\p"); Rebrancher
    Voir "$f, projection refusee, puis vidage reussi : rien de perdu" { "$r3, $x, $([Vr]::Fausses("$d\p"))" } 'reussi, 0, 0'
}
Voir 'ejection sans refus' { [Vr]::Retrait((Identite)) } 'accorde'; Rebrancher
foreach ($c in $tous) { Lancer "$Kit\apfshfs-disk.exe" "$($c[0]): /C"; Voir "$($c[1]) : volume sain" { $script:code } 0 }
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

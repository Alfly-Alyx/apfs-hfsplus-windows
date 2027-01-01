# Volumes remplis jusqu'au dernier bloc pendant que des ecritures acceptees attendent encore dans le cache de Windows. Aucune ne doit se perdre,
# et supprimer doit rester possible. NTFS passe les memes gestes, comme repere.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.IO; using System.IO.MemoryMappedFiles; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class Ras {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = Continuer; static bool Continuer(IntPtr c, uint p) { return true; }
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Formater(string dll, string vol, string fs) {
        Fn f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        Req r = new Req(); r.Flags = 1; r.Volume = vol; r.FileSystem = fs; r.Label = "Ras"; r.Progress = Marshal.GetFunctionPointerForDelegate(oui); r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
    static Dictionary<string, KeyValuePair<int, int>> la = new Dictionary<string, KeyValuePair<int, int>>();      /* nom : graine, taille */
    static List<FileStream> ouverts = new List<FileStream>(); static List<string> noms = new List<string>(); static int graine = 1; static List<string> partis = new List<string>();
    static byte[] Suite(int g, int n) { byte[] b = new byte[n]; new Random(g).NextBytes(b); return b; }
    static int Code(Exception e) { return e.HResult & 0xffff; }
    public static void Debut() { la.Clear(); ouverts.Clear(); noms.Clear(); partis.Clear(); }
    /* Un fichier dont la suppression a reussi ne doit jamais revenir. */
    public static string Revenus() { int n = 0; string ou = ""; foreach (string f in partis) if (File.Exists(f) && ++n < 6) ou += " " + f; return n + ou; }
    static string Plein(Exception e, string ou) { if (Code(e) == 112) return null; return ou + " : " + e.GetType().Name + " " + Code(e); }
    /* Ecritures acceptees, sans vidage ; les fichiers restent ouverts. */
    public static string Attendre(string r, int combien) {
        Directory.CreateDirectory(r + "\\attente");
        for (int i = 0; i < combien; i++) {
            string f = r + "\\attente\\" + i; int g = graine++, n = 1000 + g * 37 % 15000; FileStream s = null;
            try { s = new FileStream(f, FileMode.Create, FileAccess.ReadWrite, FileShare.ReadWrite, 1); byte[] b = Suite(g, n); s.Write(b, 0, n); la[f] = new KeyValuePair<int, int>(g, n); ouverts.Add(s); noms.Add(f); }
            catch (IOException e) { if (s != null) s.Dispose(); string x = Plein(e, "ecrire"); if (x != null) return x; break; }
        }
        return ouverts.Count + " ecritures en attente";
    }
    /* Gros fichiers, puis petits, puis dossiers et fichiers vides aux noms longs. Refus d'affilee a la fin : vraiment plein. */
    public static string Remplir(string r) {
        int[] t = { 1 << 20, 65536, 4096, 1 }; int k = 0, refus = 0, vides = 0, dossiers = 0; Directory.CreateDirectory(r + "\\plein");
        foreach (int n in t) for (int d = 0; d < 20; ) {
            string f = r + "\\plein\\f" + k++; int g = graine++;
            try { using (FileStream s = new FileStream(f, FileMode.Create, FileAccess.Write, FileShare.None, 1)) { byte[] b = Suite(g, n); s.Write(b, 0, n); } la[f] = new KeyValuePair<int, int>(g, n); d = 0; }
            catch (IOException e) { string x = Plein(e, "remplir"); if (x != null) return x; refus++; d++; try { File.Delete(f); } catch (IOException z) { return "effacer un refuse : " + Code(z); } }
            if (k > 60000) break;
        }
        for (int d = 0, i = 0; d < 50 && i < 12000; i++) {
            string l = new string((char)('a' + i % 26), 100); if (r.StartsWith("S")) l = l.Substring(0, 20);
            try { string c = r + "\\plein\\d" + i + l; Directory.CreateDirectory(c); dossiers++; string f = c + "\\" + i + l; File.WriteAllBytes(f, new byte[0]); la[f] = new KeyValuePair<int, int>(0, 0); vides++; d = 0; }
            catch (IOException e) { string x = Plein(e, "dossier"); if (x != null) return x; d++; refus++; }
        }
        return la.Count + " fichiers, dont " + vides + " vides, " + dossiers + " dossiers, " + refus + " refus";
    }
    /* Vide ce qui attendait : rien ne peut plus etre refuse. */
    public static string Vider(bool jusquAuDisque) {
        int faux = 0; string ou = "";
        for (int i = 0; i < ouverts.Count; i++) try { ouverts[i].Flush(jusquAuDisque); } catch (Exception e) { faux++; if (faux < 4) ou += " " + noms[i] + " " + Code(e); }
        foreach (FileStream s in ouverts) try { s.Dispose(); } catch (Exception e) { faux++; ou += " fermer " + Code(e); }
        ouverts.Clear(); return faux + ou;
    }
    /* Un fichier deja la est reecrit par projection, sur un volume plein. */
    public static string Projeter(string r) {
        int faits = 0; var l = new List<string>(la.Keys); foreach (string f in l) {
            int n = la[f].Value; if (n < 8192 || faits == 30) continue; int g = graine++; byte[] b = Suite(g, n);
            try { using (var m = MemoryMappedFile.CreateFromFile(f, FileMode.Open)) using (var v = m.CreateViewAccessor(0, n)) { v.WriteArray(0, b, 0, n); v.Flush(); } } catch (IOException e) { return "projection refusee : " + Code(e); }
            la[f] = new KeyValuePair<int, int>(g, n); faits++;
        }
        return faits + " reecrits";
    }
    public static string Relire() {
        int faux = 0; string ou = "";
        foreach (var k in la) { string x = null; try { byte[] b = File.ReadAllBytes(k.Key), s = k.Value.Value == 0 ? new byte[0] : Suite(k.Value.Key, k.Value.Value); if (b.Length != s.Length) x = "taille " + b.Length; else for (int i = 0; i < b.Length; i++) if (b[i] != s[i]) { x = "octet " + i; break; } } catch (Exception e) { x = "erreur " + Code(e); } if (x != null) { faux++; if (faux < 6) ou += " | " + k.Key + " " + x; } }
        return faux + ou;
    }
    /* Une suppression sur trois ; un volume plein doit le permettre. */
    public static string Effacer(int combien) {
        int refus = 0, faits = 0, i = 0; string ou = ""; foreach (string f in new List<string>(la.Keys)) { if (i++ % 3 != 0) continue; if (faits + refus == combien) break; try { File.Delete(f); la.Remove(f); partis.Add(f); faits++; } catch (IOException e) { refus++; ou += " " + Code(e); } }
        return refus + (ou.Length > 60 ? ou.Substring(0, 60) : ou);
    }
}
'@
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $mo = 120      # R, sans journal : le driver s'en fait un a l'ouverture, bien petit quand le volume est deja plein
@("create vdisk file=C:\essai\r.vhdx maximum=$($mo * 6) type=expandable", 'attach vdisk', 'convert gpt', "create partition primary size=$mo", 'assign letter=N', "create partition primary size=$mo", 'assign letter=P', "create partition primary size=$mo", 'assign letter=Q', "create partition primary size=$mo", 'assign letter=R', 'create partition primary', 'assign letter=S') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
foreach ($c in @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('R', 'HFS+'), @('S', 'HFS')) { Voir "$($c[1]) formate" { [Ras]::Formater($dll, "\??\$($c[0]):", $c[1]) } 0 }
function Rebrancher { Disque 'r' 'detach vdisk' | Out-Null; Start-Sleep 1; Disque 'r' 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 60 -and -not ((Test-Path N:\) -and (Test-Path P:\) -and (Test-Path Q:\) -and (Test-Path R:\) -and (Test-Path S:\)); $i++) { Start-Sleep -Milliseconds 500 }; Start-Sleep 1 }
$t0 = Get-Date
foreach ($c in @('N', 'NTFS'), @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('R', 'HFS+'), @('S', 'HFS')) {
    $l, $f = $c; $d = "${l}:"; $repere = $f -eq 'NTFS'; Note "== $f sur $d"; [Ras]::Debut()
    foreach ($tour in 1, 2) {
        New-Item "$d\t$tour" -ItemType Directory -ErrorAction SilentlyContinue | Out-Null; $r = "$d\t$tour"
        $a = [Ras]::Attendre($r, 400); Note "   $a"; $p = [Ras]::Remplir($r); Note "   $p ; libre : $((Get-PSDrive $l).Free)"
        if (-not $repere) { Voir "$f, tour $tour : seuls refus, disque plein" { "$a $p" -match 'en attente .* refus$' } }
        $v = [Ras]::Vider($tour -eq 1)
        if ($repere) { Note "   repere NTFS : vidage $v, projection $([Ras]::Projeter($r)), contenus faux $([Ras]::Relire()), suppressions refusees $([Ras]::Effacer(100))"; continue }
        Voir "$f, tour $tour : ecritures acceptees, aucune refusee au vidage" { $v } '0'
        Voir "$f, tour $tour : projection" { [Ras]::Projeter($r) } '30 reecrits'
        Voir "$f, tour $tour : contenus" { [Ras]::Relire() } '0'
        Voir "$f, tour $tour : vidage du volume" { Write-VolumeCache $l } ''
        Rebrancher; Voir "$f, tour $tour : contenus apres un debranchement" { [Ras]::Relire() } '0'
        Voir "$f, tour $tour : suppressions sur le volume plein" { [Ras]::Effacer($(if ($tour -eq 1) { 1000 } else { 100 })) } '0'
        [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f, tour $tour : volume sain" { $script:code } 0
        Rebrancher; Voir "$f, tour $tour : contenus a la fin" { [Ras]::Relire() } '0'; Voir "$f, tour $tour : aucun fichier supprime n'est revenu" { [Ras]::Revenus() } '0'
    }
}
Voir 'aucun evenement 55' { Evenements $t0 } 0
Voir 'aucune ecriture perdue annoncee par Windows' { @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 50, 57, 140, 137; StartTime = $t0 } -ErrorAction SilentlyContinue | ForEach-Object { Note "   $($_.Id) $($_.Message -replace '\s+', ' ')"; $_ }).Count } 0
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

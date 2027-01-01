# Memoire du noyau rendue par le driver : sa propre etiquette (HFSp), objets Device et File, comptes avant et apres de longues series, sur les
# trois formats. Un seul montage ou les memes gestes se repetent ; retraits ordinaires ; retraits avec des fichiers ouverts ; retraits apres que le
# disque a refuse des ecritures. Gestes refuses compris : partage, droits, noms impossibles, demandes inconnues.
# -Retraits (fuites-retraits.ps1) : seulement des disques retires pendant que des programmes ecrivent, avec NTFS comme repere.
param([string]$Kit, [switch]$Retraits)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.IO; using System.IO.MemoryMappedFiles; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Fu {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool MoveFileEx(string de, string vers, uint f);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateHardLink(string neuf, string deja, IntPtr a);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateSymbolicLink(string neuf, string vers, uint f);
    [DllImport("ntdll")] static extern int NtQuerySystemInformation(int c, IntPtr b, int l, out int n);
    [DllImport("ntdll")] static extern int NtQueryObject(IntPtr h, int c, IntPtr b, int l, out int n);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = Continuer; static bool Continuer(IntPtr c, uint p) { return true; }
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Formater(string dll, string vol, string fs) {
        Fn f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        Req r = new Req(); r.Flags = 1; r.Volume = vol; r.FileSystem = fs; r.Label = "Fuites"; r.Progress = Marshal.GetFunctionPointerForDelegate(oui); r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
    /* SystemPoolTagInformation : pour chaque etiquette, blocs et octets tenus. */
    public static Dictionary<string, long[]> Etiquettes() {
        var r = new Dictionary<string, long[]>(); int n, l = 4 << 20; IntPtr b = Marshal.AllocHGlobal(l);
        if (NtQuerySystemInformation(22, b, l, out n) == 0) for (int i = 0, k = Marshal.ReadInt32(b); i < k; i++) {
            IntPtr p = b + 8 + 40 * i; string t = ""; for (int j = 0; j < 4; j++) t += (char)Marshal.ReadByte(p, j);
            r[t] = new long[] { (long)(uint)Marshal.ReadInt32(p, 4) - (uint)Marshal.ReadInt32(p, 8) + (uint)Marshal.ReadInt32(p, 24) - (uint)Marshal.ReadInt32(p, 28), Marshal.ReadInt64(p, 16) + Marshal.ReadInt64(p, 32) };
        }
        Marshal.FreeHGlobal(b); return r;
    }
    public static long Blocs() { long[] v; return Etiquettes().TryGetValue("HFSp", out v) ? v[0] : 0; }
    public static long Octets() { long[] v; return Etiquettes().TryGetValue("HFSp", out v) ? v[1] : 0; }
    /* Etiquettes qui ont le plus grandi, pour chercher. */
    public static string Grandi(Dictionary<string, long[]> a, Dictionary<string, long[]> b) {
        var l = new List<KeyValuePair<long, string>>(); foreach (var k in b) { long[] v; long d = k.Value[1] - (a.TryGetValue(k.Key, out v) ? v[1] : 0), c = k.Value[0] - (v == null ? 0 : v[0]); if (d > 4096) l.Add(new KeyValuePair<long, string>(d, k.Key + " +" + d + " (" + c + " blocs)")); }
        l.Sort(delegate(KeyValuePair<long, string> x, KeyValuePair<long, string> y) { return y.Key.CompareTo(x.Key); }); string s = ""; for (int i = 0; i < l.Count && i < 8; i++) s += (i > 0 ? ", " : "") + l[i].Value; return s;
    }
    /* IoFc : 160 octets environ gardes par Windows pour certains liens, constat de XFS. */
    public static string Contextes() { long[] v; return Etiquettes().TryGetValue("IoFc", out v) ? "IoFc " + v[1] + " octets en " + v[0] + " blocs" : "IoFc absente"; }
    public static int Objets(string type) {
        IntPtr b = Marshal.AllocHGlobal(1 << 20); int n, r = -1; if (NtQueryObject(IntPtr.Zero, 3, b, 1 << 20, out n) != 0) return -1;
        IntPtr p = b + 8; for (int i = 0, t = Marshal.ReadInt32(b); i < t; i++) {
            int l = Marshal.ReadInt16(p) & 0xffff, m = Marshal.ReadInt16(p + 2) & 0xffff; if (Marshal.PtrToStringUni(Marshal.ReadIntPtr(p + 8), l / 2) == type) r = Marshal.ReadInt32(p + 16);
            p = p + 104 + ((m + 7) & ~7);
        }
        Marshal.FreeHGlobal(b); return r;
    }
    /* ---- disque virtuel ---- */
    [StructLayout(LayoutKind.Sequential)] struct Genre { public uint Id; public Guid Qui; }
    [DllImport("virtdisk", CharSet = CharSet.Unicode)] static extern int OpenVirtualDisk(ref Genre g, string f, uint acces, uint d, IntPtr p, out IntPtr h);
    [DllImport("virtdisk")] static extern int AttachVirtualDisk(IntPtr h, IntPtr sd, uint d, uint x, IntPtr p, IntPtr o);
    [DllImport("virtdisk")] static extern int DetachVirtualDisk(IntPtr h, uint d, uint x);
    [DllImport("virtdisk", CharSet = CharSet.Unicode)] static extern int GetVirtualDiskPhysicalPath(IntPtr h, ref int l, StringBuilder s);
    [DllImport("kernel32")] static extern bool CloseHandle(IntPtr h);
    static IntPtr dv; public static string Ou;
    public static string Brancher(string f, string d) {
        var g = new Genre(); g.Id = 3; g.Qui = new Guid("EC984AEC-A0F9-47E9-901F-71415A66345B"); int e = OpenVirtualDisk(ref g, f, 0x003F0000, 0, IntPtr.Zero, out dv); if (e != 0) return "ouvrir " + e;
        if ((e = AttachVirtualDisk(dv, IntPtr.Zero, 0, 0, IntPtr.Zero, IntPtr.Zero)) != 0) return "brancher " + e;
        var s = new StringBuilder(260); int l = 520; GetVirtualDiskPhysicalPath(dv, ref l, s); Ou = s.ToString();
        for (int i = 0; i < 300; i++) { if (Directory.Exists(d + "\\")) return "branche"; Thread.Sleep(50); } return "pas de lettre";
    }
    public static int Debrancher() { int e = DetachVirtualDisk(dv, 0, 0); CloseHandle(dv); dv = IntPtr.Zero; return e; }
    /* IOCTL_DISK_SET_DISK_ATTRIBUTES : le disque refuse toute ecriture. */
    public static string Refuser(bool non) {
        int n; var b = new byte[40]; b[0] = 40; b[8] = (byte)(non ? 2 : 0); b[16] = 2;
        using (var h = CreateFile(Ou, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(h, 0x7C0F4, b, 40, null, 0, out n, IntPtr.Zero) ? "fait" : "erreur " + Marshal.GetLastWin32Error();
    }
    /* ---- gestes ---- */
    static byte[] texte = Encoding.ASCII.GetBytes(new string('a', 700) + "ouverture lecture ecriture" + new string('b', 300));
    static byte[] Contenu(int n) { var b = new byte[n]; for (int i = 0; i < n; i += texte.Length) Buffer.BlockCopy(texte, 0, b, i, Math.Min(texte.Length, n - i)); return b; }
    static int refus; static void Refus(Action a) { try { a(); } catch (Exception) { refus++; } }
    static bool Demande(string f, uint acces, uint code, byte[] i, int o) { int n; using (var h = CreateFile(f, acces, 7, IntPtr.Zero, 3, 0x02200000, IntPtr.Zero)) return !h.IsInvalid && DeviceIoControl(h, code, i, i == null ? 0 : i.Length, new byte[o], o, out n, IntPtr.Zero); }
    static List<object> tenus = new List<object>();
    /* tenir : laisser ouverts un fichier modifie, un dossier, une projection et le volume. */
    public static int Gestes(string d, int tour, bool tenir) {
        string r = d + "\\essai" + tour; refus = 0; Directory.CreateDirectory(r + "\\sous\\dossier");
        using (var w = new FileSystemWatcher(r)) {
            w.IncludeSubdirectories = true; w.Changed += delegate { }; w.EnableRaisingEvents = true;
            for (int i = 0; i < 20; i++) File.WriteAllBytes(r + "\\fichier numero " + i, Contenu(500 + i * 9000));
            using (var s = new FileStream(r + "\\direct", FileMode.Create, FileAccess.ReadWrite, FileShare.None, 4096, (FileOptions)0x20000000 | FileOptions.WriteThrough)) Refus(delegate { s.Write(Contenu(65536), 0, 65536); s.Position = 0; s.Read(new byte[65536], 0, 65536); });
            using (var m = MemoryMappedFile.CreateFromFile(r + "\\projete", FileMode.Create, null, 300000)) using (var v = m.CreateViewAccessor()) for (int i = 0; i < 300000; i += 4096) v.Write(i, i);
            for (int i = 0; i < 20; i++) File.ReadAllBytes(r + "\\fichier numero " + i);
            using (var s = new FileStream(r + "\\fichier numero 3", FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite)) { s.Lock(10, 100); Refus(delegate { using (var t = new FileStream(r + "\\fichier numero 3", FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite)) t.Lock(50, 10); }); s.Unlock(10, 100); }
            for (int k = 0; k < 8; k++) {
                using (var s = new FileStream(r + "\\fichier numero 1", FileMode.Open, FileAccess.Read, FileShare.None)) { Refus(delegate { File.ReadAllBytes(r + "\\fichier numero 1"); }); Refus(delegate { File.WriteAllBytes(r + "\\fichier numero 1", texte); }); Refus(delegate { File.Delete(r + "\\fichier numero 1"); }); }
                Refus(delegate { File.ReadAllBytes(r + "\\absent"); }); Refus(delegate { File.ReadAllBytes(r + "\\absent\\plus loin"); }); Refus(delegate { File.ReadAllBytes(r + "\\sous"); }); Refus(delegate { Directory.GetFiles(r + "\\fichier numero 1"); });
                Refus(delegate { new FileStream(r + "\\fichier numero 2", FileMode.CreateNew).Dispose(); }); Refus(delegate { Directory.Delete(r + "\\sous"); }); if (CreateFile(r + "\\nom*interdit", 0x80000000, 7, IntPtr.Zero, 2, 0, IntPtr.Zero).IsInvalid) refus++;
                using (var h = CreateFile(@"\\.\" + d, 0x80000000, 0, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (CreateFile(@"\\.\" + d, 0x80000000, 0, IntPtr.Zero, 3, 0, IntPtr.Zero).IsInvalid) refus++;
                if (!Demande(r, 0x80000000, 0x9FFFC, null, 100)) refus++; if (!Demande(r + "\\fichier numero 1", 0x80, 0x900A8, null, 16384)) refus++;
                if (!MoveFileEx(r + "\\sous", r + "\\sous\\dossier\\dedans", 0)) refus++; if (!MoveFileEx(r + "\\fichier numero 5", r + "\\fichier numero 6", 0)) refus++;
            }
            MoveFileEx(r + "\\fichier numero 5", r + "\\sous\\neuf", 0); MoveFileEx(r + "\\fichier numero 6", r + "\\sous\\neuf", 1); MoveFileEx(r + "\\sous", r + "\\autre", 0);
            CreateHardLink(r + "\\second", r + "\\fichier numero 7", IntPtr.Zero); if (CreateSymbolicLink(r + "\\lien", "fichier numero 7", 2) || CreateSymbolicLink(r + "\\lien", "fichier numero 7", 0)) File.ReadAllBytes(r + "\\lien");
            File.SetAttributes(r + "\\fichier numero 8", FileAttributes.Hidden | FileAttributes.ReadOnly); Directory.SetLastWriteTime(r + "\\autre", new DateTime(2020, 1, 1)); File.SetAttributes(r + "\\fichier numero 8", FileAttributes.Normal);
            for (int i = 10; i < 14; i++) Demande(r + "\\fichier numero " + i, 0xC0000000, 0x9C040, new byte[] { 1, 0 }, 0); File.ReadAllBytes(r + "\\fichier numero 12"); Demande(r + "\\fichier numero 12", 0xC0000000, 0x9C040, new byte[] { 0, 0 }, 0);
            using (var s = new FileStream(r + "\\fichier numero 13", FileMode.Open, FileAccess.ReadWrite)) { s.Position = 1000; s.WriteByte(1); }
            var g = new byte[24]; Demande(r + "\\fichier numero 19", 0x80, 0x92848, g, 24);
            foreach (string f in Directory.EnumerateFileSystemEntries(r, "*", SearchOption.AllDirectories)) File.GetAttributes(f); Directory.GetFiles(r, "fich*1?");
            new DriveInfo(d).TotalFreeSpace.ToString(); Demande(@"\\.\" + d, 0x80000000, 0x90078, null, 4); Demande(d + "\\", 0x80, 0x92854, null, 8);
            using (new FileStream(r + "\\ephemere", FileMode.Create, FileAccess.Write, FileShare.Delete, 4096, FileOptions.DeleteOnClose)) { }
        }
        if (tenir) {
            var s = new FileStream(d + "\\ouvert", FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.ReadWrite); s.Write(Contenu(500000), 0, 500000); s.Flush(); tenus.Add(s);
            tenus.Add(CreateFile(r, 0x80000000, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)); tenus.Add(CreateFile(@"\\.\" + d, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero));
            var m = MemoryMappedFile.CreateFromFile(d + "\\carte" + tour, FileMode.Create, null, 200000); var v = m.CreateViewAccessor(); for (int i = 0; i < 200000; i += 4096) v.Write(i, i); tenus.Add(v); tenus.Add(m);
        }
        else for (int i = 0; ; i++) try { Directory.Delete(r, true); break; } catch (IOException) { if (i == 40) throw; Thread.Sleep(50); }
        return refus;
    }
    /* Trois programmes ecrivent sans arret : par le cache, sans cache, par projection. Le disque part au milieu. */
    static volatile bool assez; static long ecrits; static int fautes; static List<Thread> fils = new List<Thread>();
    /* Sans cet attribut, .NET ne laisse pas attraper une page illisible : le programme s'arrete. */
    [System.Runtime.ExceptionServices.HandleProcessCorruptedStateExceptions, System.Security.SecurityCritical]
    static bool Projeter(string f, int i) { try { using (var m = MemoryMappedFile.CreateFromFile(f, FileMode.OpenOrCreate, null, 400000)) using (var v = m.CreateViewAccessor()) for (int j = 0; j < 400000; j += 4096) v.Write(j, i); return true; } catch (Exception) { return false; } }
    public static void Ecrire(string d, int tour) {
        assez = false; ecrits = 0; fautes = 0; fils.Clear();
        for (int k = 0; k < 3; k++) { int q = k; var t = new Thread(delegate() {
            for (int i = 0; !assez; i++) try {
                string f = d + "\\w" + q + "_" + (i % 12);
                if (q == 2) { if (!Projeter(f, i)) { Interlocked.Increment(ref fautes); Thread.Sleep(20); } }
                else using (var s = new FileStream(f, FileMode.Create, FileAccess.Write, FileShare.Read, 4096, q == 1 ? (FileOptions)0x20000000 : FileOptions.None)) for (int j = 0; j < 30; j++) { s.Write(Contenu(65536), 0, 65536); Interlocked.Add(ref ecrits, 65536); }
            } catch (Exception) { Interlocked.Increment(ref fautes); Thread.Sleep(20); }
        }); t.IsBackground = true; t.Start(); fils.Add(t); }
    }
    public static string Finir() { Thread.Sleep(300); assez = true; int restes = 0; foreach (var t in fils) if (!t.Join(90000)) restes++; GC.Collect(); GC.WaitForPendingFinalizers(); return (ecrits >> 20) + " Mio, " + fautes + " erreurs" + (restes > 0 ? ", " + restes + " PROGRAMMES BLOQUES" : ""); }
    public static void Lacher() { foreach (object o in tenus) try { ((IDisposable)o).Dispose(); } catch (Exception) { } tenus.Clear(); GC.Collect(); GC.WaitForPendingFinalizers(); }
    /* Ecritures dans le cache, que le disque refusera ensuite. */
    public static string Salir(string d, int tour) { try { for (int i = 0; i < 6; i++) File.WriteAllBytes(d + "\\sale" + i, Contenu(200000 + tour * 1000)); if (tour % 2 == 0) File.Delete(d + "\\sale3"); return "ecrit"; } catch (Exception e) { return e.GetType().Name; } }
    public static string Insister(string d) { string s = ""; try { File.WriteAllBytes(d + "\\apres", Contenu(100000)); s = "ecrit"; } catch (Exception e) { s = e.GetType().Name; } try { using (var f = new FileStream(d + "\\sale1", FileMode.Open, FileAccess.ReadWrite)) { f.Write(texte, 0, 100); f.Flush(true); } s += ", vide"; } catch (Exception e) { s += ", " + e.GetType().Name; } return s; }
}
'@
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
# Tout est retire : ce que le driver tient encore. Un volume mort dont la derniere reference vient de tomber part au montage suivant.
function Reste { $v = @(); for ($i = 0; $i -lt 40; $i++) { Start-Sleep 1; $v += [Fu]::Octets(); if (-not $v[-1] -or ($i -ge 30 -and $v[-1] -eq $v[-3])) { break } }; $v[-1] }
Note "   au depart : $([Fu]::Octets()) octets en $([Fu]::Blocs()) blocs, $([Fu]::Objets('Device')) objets Device"
Voir 'l etiquette du driver se lit' { [Fu]::Etiquettes().Count -gt 100 }
if ($Retraits) {
    foreach ($fs in 'NTFS', 'APFS', 'HFS+ journaled', 'HFS+', 'HFS') {
        $f = "C:\essai\r$($fs -replace '\+', 'p' -replace ' .*', 'j').vhdx"; Remove-Item $f -ErrorAction SilentlyContinue; Note "== $fs, disque retire pendant des ecritures"
        @("create vdisk file=$f maximum=300 type=expandable", 'attach vdisk', 'create partition primary', $(if ($fs -eq 'NTFS') { 'format fs=ntfs quick label=Fuites' }), 'assign letter=V') | Where-Object { $_ } | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
        if ($fs -ne 'NTFS') { Voir "$fs, formater" { [Fu]::Formater($dll, '\??\V:', $fs) } 0 }
        @("select vdisk file=$f", 'detach vdisk') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null
        for ($t = 0; $t -lt 4; $t++) { $null = [Fu]::Brancher($f, 'V:'); $null = [Fu]::Gestes('V:', $t, $false); $null = [Fu]::Debrancher() }
        $r0 = Reste; $o0 = [Fu]::Objets('Device'); $n0 = [Fu]::Objets('File'); $e0 = [Fu]::Etiquettes(); Note "   apres 4 retraits ordinaires : $r0 octets a nous, $o0 objets Device, $n0 objets File, $([Fu]::Contextes())"
        $pris = @(); for ($t = 0; $t -lt 18; $t++) {
            $b = [Fu]::Brancher($f, 'V:'); if ($b -ne 'branche') { Voir "$fs, branchement $t" { $b } 'branche'; $null = [Fu]::Debrancher(); break }
            [Fu]::Ecrire('V:', $t); Start-Sleep -Milliseconds (150 + 70 * $t); $null = [Fu]::Debrancher(); $pris += [Fu]::Finir()
        }
        Note "   $($pris -join ' ; ')"; if ($fs -ne 'NTFS') { Voir "$fs, aucun programme bloque" { @($pris -match 'BLOQUES').Count } 0 }
        foreach ($s in 5, 55, 120) { Start-Sleep $s; $r5 = [Fu]::Octets(); $o5 = [Fu]::Objets('Device'); Note "   $s s plus tard : $r5 octets a nous, $o5 objets Device, $([Fu]::Objets('File')) objets File, $([Fu]::Contextes())"; if ($r5 -le $r0 -and $o5 -le $o0) { break } }
        Note "   etiquettes du noyau qui ont grandi, toutes origines : $([Fu]::Grandi($e0, [Fu]::Etiquettes()))"
        if ($fs -eq 'NTFS') { $script:repere = $o5 - $o0; Note "   NTFS garde $script:repere objets Device" } else {
            Voir "$fs, retraits pendant des ecritures : memoire rendue" { $r5 -le $r0 }; Voir "$fs, volumes : pas plus que NTFS" { $o5 - $o0 -le [Math]::Max($script:repere, 0) + 2 }
            $null = [Fu]::Brancher($f, 'V:'); Voir "$fs, se monte encore" { [Cle]::Infos('V:\') } "$($fs -replace ' .*') Fuites"; Lancer "$Kit\apfshfs-disk.exe" 'V: /C'; Voir "$fs, volume sain" { $script:code } 0; $null = [Fu]::Debrancher()
        }
    }
    Note "FIN : $script:rate echec(s)"
    exit [Math]::Min($script:rate, 1)
}
foreach ($fs in 'APFS', 'HFS+ journaled', 'HFS+', 'HFS') {
    $f = "C:\essai\f$($fs -replace '\+', 'p' -replace ' .*', 'j').vhdx"; Remove-Item $f -ErrorAction SilentlyContinue; Note "== $fs"
    @("create vdisk file=$f maximum=170 type=expandable", 'attach vdisk', 'create partition primary', 'assign letter=V') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Voir "$fs, formater" { [Fu]::Formater($dll, '\??\V:', $fs) } 0
    @("select vdisk file=$f", 'detach vdisk') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null
    for ($t = 0; $t -lt 4; $t++) { $b = [Fu]::Brancher($f, 'V:'); $r = [Fu]::Gestes('V:', $t, $false); if ($t -eq 3) { $monte = [Fu]::Octets(); Note "   $b, $r gestes refuses, volume monte : $monte octets" }; $null = [Fu]::Debrancher() }
    $r0 = Reste; $o0 = [Fu]::Objets('Device'); $e0 = [Fu]::Etiquettes(); Note "   apres 4 branchements : $r0 octets, $o0 objets Device, $([Fu]::Contextes())"
    Voir "$fs, le volume monte se voit dans le compte" { $monte -gt $r0 }

    $null = [Fu]::Brancher($f, 'V:'); $tenu = @(); $objets = @(); for ($t = 0; $t -lt 45; $t++) { $null = [Fu]::Gestes('V:', 100 + $t, $false); if ($t % 15 -eq 14) { Write-VolumeCache V; Start-Sleep 5; $tenu += [Fu]::Octets(); $objets += [Fu]::Objets('File') } }
    Note "   un seul montage, memes gestes : $($tenu -join ', ') octets apres 15, 30 et 45 fois, objets File $($objets -join ', '), $([Fu]::Contextes())"; Voir "$fs, un seul montage : ne grandit pas" { $tenu[2] -le $tenu[0] * 1.1 -or ($tenu[2] -lt 6MB -and $objets[2] - $objets[0] -lt 400) }   # le moteur garde 4 Mio d'index au plus (hi_w_open) ; l'antivirus et Windows gardent des fichiers
    $null = [Fu]::Debrancher(); $r1 = Reste; Voir "$fs, un seul montage, puis retrait : tout est rendu" { $r1 -le $r0 }

    for ($t = 0; $t -lt 15; $t++) { $null = [Fu]::Brancher($f, 'V:'); $null = [Fu]::Gestes('V:', 200 + $t, $false); $null = [Fu]::Debrancher() }
    $r2 = Reste; Note "   15 retraits : $r2 octets, $([Fu]::Objets('Device')) objets Device, $([Fu]::Contextes())"; Voir "$fs, retraits : tout est rendu" { $r2 -le $r0 }
    for ($t = 0; $t -lt 15; $t++) { $null = [Fu]::Brancher($f, 'V:'); $null = [Fu]::Gestes('V:', 300 + $t, $true); $null = [Fu]::Debrancher(); [Fu]::Lacher() }
    $null = [Fu]::Brancher($f, 'V:'); Remove-Item V:\* -Recurse -Force -ErrorAction SilentlyContinue; $null = [Fu]::Debrancher()
    $r3 = Reste; Note "   15 retraits, fichiers, dossier, projection et volume ouverts : $r3 octets, $([Fu]::Objets('Device')) objets Device, $([Fu]::Contextes())"; Voir "$fs, retraits en cours d usage : tout est rendu" { $r3 -le $r0 }

    # XFS : apres 64 retraits de ce genre, plus aucun volume ne se montait.
    $vus = @{}; for ($t = 0; $t -lt 70; $t++) {
        $b = [Fu]::Brancher($f, 'V:'); if ($b -ne 'branche') { Voir "$fs, branchement $t apres des refus" { $b } 'branche'; $null = [Fu]::Debrancher(); break }
        $s = [Fu]::Salir('V:', $t); $q = [Fu]::Refuser($true); $i = [Fu]::Insister('V:'); if ($t % 10 -eq 0) { Start-Sleep 3 }; $null = [Fu]::Refuser($false); if ($t % 3 -eq 0) { $null = [Fu]::Refuser($true) }; $null = [Fu]::Debrancher(); $vus["$s ; refus $q ; ensuite $i"]++
    }
    $vus.Keys | ForEach-Object { Note "      $($vus[$_]) fois : $_" }
    $r4 = Reste; $o4 = [Fu]::Objets('Device'); Note "   $t retraits apres un refus d'ecriture : $r4 octets, $o4 objets Device, $([Fu]::Contextes())"
    Voir "$fs, retraits apres un refus : tout est rendu" { $r4 -le $r0 }; Voir "$fs, aucun volume abandonne" { $o4 -le $o0 + 3 }
    $null = [Fu]::Brancher($f, 'V:'); Voir "$fs, se monte et s'ecrit encore" { $null = [Fu]::Gestes('V:', 999, $false); [Cle]::Infos('V:\') } "$($fs -replace ' .*') Fuites"
    Lancer "$Kit\apfshfs-disk.exe" 'V: /C'; Voir "$fs, volume sain" { $script:code } 0; $null = [Fu]::Debrancher()
    $e1 = [Fu]::Etiquettes(); Note "   etiquettes du noyau qui ont grandi, toutes origines : $([Fu]::Grandi($e0, $e1))"
}
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

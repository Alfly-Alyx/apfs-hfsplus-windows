# Commun a vitesse.ps1 et retrait.ps1 : mesures, driver installe sans verificateur de pilotes, disque d'essai en V:. $Kit et $Mode viennent de l'appelant.
$pc = Get-CimInstance Win32_ComputerSystem
if ("$($pc.Manufacturer) $($pc.Model)" -notmatch 'Virtual|VMware|QEMU|KVM|innotek|Parallels|Xen') { "A lancer uniquement dans une machine virtuelle."; exit 1 }
if (-not $Pilote) { $Pilote = $Kit }        # dossier de pilote\ et d'essai.cer : un autre driver, pour comparer
$ErrorActionPreference = 'Continue'; [Console]::OutputEncoding = New-Object Text.UTF8Encoding($false)
[Threading.Thread]::CurrentThread.CurrentCulture = 'en-US'
$montre = [Diagnostics.Stopwatch]::StartNew()
function Note($m) { [Console]::WriteLine("$([int]$montre.Elapsed.TotalSeconds)s $m") }
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class V {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool FlushFileBuffers(SafeFileHandle h);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr n, uint m);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeleteFile(string n);
    [DllImport("kernel32")] static extern IntPtr VirtualAlloc(IntPtr a, IntPtr s, uint t, uint p);
    const int M = 1 << 20; static IntPtr p; static Random r = new Random(1);
    static V() { p = VirtualAlloc(IntPtr.Zero, (IntPtr)M, 0x3000, 4); var b = new byte[M]; r.NextBytes(b); Marshal.Copy(b, 0, p, M); }
    static SafeFileHandle O(string n, uint a, uint d, uint f) { var h = CreateFile(n, a, 7, IntPtr.Zero, d, f, IntPtr.Zero); if (h.IsInvalid) throw new Exception(n + " : erreur " + Marshal.GetLastWin32Error()); return h; }
    static void E(bool ok) { if (!ok) throw new Exception("erreur " + Marshal.GetLastWin32Error()); }
    static double S(Stopwatch w) { return w.Elapsed.TotalSeconds; }
    public static void Vider(string d) { using (var h = O(@"\\.\" + d, 0xC0000000, 3, 0)) E(FlushFileBuffers(h)); }
    /* Verrouille et demonte : la prochaine lecture vient du disque. */
    public static void Froid(string d) {
        int n; using (var h = O(@"\\.\" + d, 0xC0000000, 3, 0)) {
            bool ok = false; for (int i = 0; i < 40 && !ok; i++) { ok = DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); if (!ok) Thread.Sleep(100); }
            E(ok); E(DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero));
        }
        Directory.GetFiles(d + "\\");
    }
    /* Ecrit des fichiers comme une copie ordinaire et ferme chacun ; en renomme un, et efface le premier du tour d'avant. */
    public static void Ecrire(string d, int tour) {
        if (tour > 0) DeleteFile(d + "\\t" + (tour - 1) + "_0");
        for (int i = 0; i < 6; i++) File.WriteAllBytes(d + "\\t" + tour + "_" + i, Contenu(tour, i));
        File.Move(d + "\\t" + tour + "_5", d + "\\t" + tour + "_renomme");
    }
    /* Ecrire, puis copie brute du disque sans passer par le systeme de fichiers : ce qui y est, comme si on l'avait retire a cet instant. */
    public static string Photo(string d, int disque, int taille, int tour, string image) {
        int n; IntPtr q = VirtualAlloc(IntPtr.Zero, (IntPtr)taille, 0x3000, 4); var b = new byte[taille]; Marshal.Copy(b, 0, q, taille); double t;
        using (var h = O(@"\\.\PhysicalDrive" + disque, 0x80000000, 3, 0x20000000)) {
            Ecrire(d, tour);
            var w = Stopwatch.StartNew(); for (int k = 0; k < taille; k += 4 * M) E(ReadFile(h, (IntPtr)((long)q + k), Math.Min(4 * M, taille - k), out n, IntPtr.Zero)); t = w.Elapsed.TotalMilliseconds;
        }
        Marshal.Copy(q, b, 0, taille); VirtualFree(q, IntPtr.Zero, 0x8000); File.WriteAllBytes(image, b); return string.Format("{0:0} ms", t);
    }
    [DllImport("kernel32")] static extern bool VirtualFree(IntPtr a, IntPtr s, uint t);
    /* Remplace le contenu d'un .vhd fixe (donnees brutes, puis 512 octets de description). */
    public static void Remettre(string image, string vhd) { var b = File.ReadAllBytes(image); using (var f = new FileStream(vhd, FileMode.Open)) f.Write(b, 0, b.Length); }
    static byte[] Contenu(int tour, int i) { var b = new byte[i == 4 ? 3000000 : 1000 + 9000 * i]; new Random(tour * 10 + i).NextBytes(b); return b; }
    public static string Verifier(string d, int tour) {
        int bons = 0; string faux = "";
        for (int i = 0; i < 6; i++) {
            string f = d + "\\t" + tour + "_" + (i == 5 ? "renomme" : i.ToString()); var c = Contenu(tour, i); byte[] b;
            try { b = File.ReadAllBytes(f); } catch (Exception) { faux += " " + i + ":absent"; continue; }
            int k = 0; while (k < b.Length && k < c.Length && b[k] == c[k]) k++; if (k == c.Length && b.Length == k) bons++; else faux += " " + i + ":" + b.Length + " octets, bons jusqu'a " + k;
        }
        if (tour > 0 && File.Exists(d + "\\t" + (tour - 1) + "_0")) faux += " effacement:perdu";
        return bons + "/6" + faux;
    }
    static double[] Aleatoire(SafeFileHandle h, long taille, bool ecrire, bool vider) {
        var w = Stopwatch.StartNew(); int n, k = 0;
        while (S(w) < 1.5) { E(SetFilePointerEx(h, (long)r.Next((int)(taille / 4096)) * 4096, IntPtr.Zero, 0)); E(ecrire ? WriteFile(h, p, 4096, out n, IntPtr.Zero) : ReadFile(h, p, 4096, out n, IntPtr.Zero)); if (vider) E(FlushFileBuffers(h)); k++; }
        return new[] { k / S(w) };
    }
    /* Mo/s, sauf iops et fichiers par seconde */
    public static Dictionary<string, double> Tour(string d, int mo) {
        var v = new Dictionary<string, double>(); int n; Stopwatch w; string f = d + "\\grand.bin", g = d + "\\direct.bin"; double t; long T = (long)mo * M;
        using (var h = O(f, 0x40000000, 2, 0)) { w = Stopwatch.StartNew(); for (int i = 0; i < mo; i++) E(WriteFile(h, p, M, out n, IntPtr.Zero)); t = S(w); E(FlushFileBuffers(h)); }
        v["ecr_cache_avant_vidage"] = mo / t; v["ecr_cache"] = mo / S(w);
        using (var h = O(g, 0x40000000, 2, 0x20000000)) { w = Stopwatch.StartNew(); for (int i = 0; i < mo; i++) E(WriteFile(h, p, M, out n, IntPtr.Zero)); v["ecr_directe"] = mo / S(w); }
        Froid(d);
        using (var h = O(f, 0x80000000, 3, 0)) { w = Stopwatch.StartNew(); for (int i = 0; i < mo; i++) E(ReadFile(h, p, M, out n, IntPtr.Zero)); v["lec_cache_1Mo"] = mo / S(w); }
        Froid(d);
        using (var h = O(f, 0x80000000, 3, 0)) { w = Stopwatch.StartNew(); for (int i = 0; i < mo * 16; i++) E(ReadFile(h, p, 65536, out n, IntPtr.Zero)); v["lec_cache_64Ko"] = mo / S(w); }
        using (var h = O(g, 0x80000000, 3, 0x20000000)) { w = Stopwatch.StartNew(); for (int i = 0; i < mo; i++) E(ReadFile(h, p, M, out n, IntPtr.Zero)); v["lec_directe"] = mo / S(w); v["lec_4Ko_iops"] = Aleatoire(h, T, false, false)[0]; }
        using (var h = O(g, 0xC0000000, 3, 0x20000000)) v["ecr_4Ko_iops"] = Aleatoire(h, T, true, false)[0];
        using (var h = O(f, 0xC0000000, 3, 0)) v["ecr_4Ko_videe_iops"] = Aleatoire(h, T, true, true)[0];
        string q = d + "\\petits"; Directory.CreateDirectory(q); const int K = 1000;
        w = Stopwatch.StartNew(); for (int i = 0; i < K; i++) using (var h = O(q + "\\" + i, 0x40000000, 2, 0)) E(WriteFile(h, p, 4096, out n, IntPtr.Zero)); v["petits_crees"] = K / S(w);
        Vider(d); v["petits_crees_vides"] = K / S(w); Froid(d);
        w = Stopwatch.StartNew(); for (int i = 0; i < K; i++) using (var h = O(q + "\\" + i, 0x80000000, 3, 0)) E(ReadFile(h, p, 4096, out n, IntPtr.Zero)); v["petits_lus"] = K / S(w);
        w = Stopwatch.StartNew(); for (int i = 0; i < K; i++) E(DeleteFile(q + "\\" + i)); Vider(d); v["petits_effaces"] = K / S(w);
        DeleteFile(f); DeleteFile(g); Vider(d); return v;
    }
    static long[] Compte(SafeFileHandle h) { int n; var o = new byte[88]; E(DeviceIoControl(h, 0x70020, null, 0, o, 88, out n, IntPtr.Zero)); return new[] { BitConverter.ToInt64(o, 8), (long)BitConverter.ToUInt32(o, 44) }; }
    /* Quand les octets d'une ecriture ordinaire arrivent-ils sur le disque ? */
    public static string Delai(string d, int disque, int taille, bool fermer) {
        int n; string f = d + "\\delai" + taille + fermer; Vider(d); Thread.Sleep(9000);
        using (var q = O(@"\\.\PhysicalDrive" + disque, 0, 3, 0)) {
            var a = Compte(q); var h = O(f, 0x40000000, 2, 0); var w = Stopwatch.StartNew(); E(WriteFile(h, p, taille, out n, IntPtr.Zero)); double e = w.Elapsed.TotalMilliseconds, c = -1, vu = -1;
            if (fermer) { h.Close(); c = w.Elapsed.TotalMilliseconds; }
            var z = a; while (w.ElapsedMilliseconds < 12000) { z = Compte(q); if (vu < 0 && z[0] - a[0] >= taille) vu = w.Elapsed.TotalMilliseconds; Thread.Sleep(5); }
            h.Close(); DeleteFile(f);
            return string.Format("ecriture rendue a {0:0.0} ms, {1}octets sur le disque a {2} ; {3} octets en {4} ecritures en 12 s", e, fermer ? string.Format("fermeture rendue a {0:0.0} ms, ", c) : "", vu < 0 ? "plus de 12 s" : string.Format("{0:0} ms", vu), z[0] - a[0], z[1] - a[1]);
        }
    }
    public static string Compter(string d, int disque, int mo) {
        int n; Vider(d); Thread.Sleep(3000); using (var q = O(@"\\.\PhysicalDrive" + disque, 0, 3, 0)) { var a = Compte(q); using (var h = O(d + "\\compte.bin", 0x40000000, 2, 0)) { for (int i = 0; i < mo; i++) E(WriteFile(h, p, M, out n, IntPtr.Zero)); E(FlushFileBuffers(h)); } var z = Compte(q); return (z[1] - a[1]) + " ecritures, " + (z[0] - a[0]) + " octets"; }
    }
    /* Ce que coute, en ecritures, une petite modification videe sur le disque. */
    public static string Vidages(string d, int disque) {
        int n; string f = d + "\\vidages.bin"; using (var h = O(f, 0xC0000000, 2, 0)) { for (int i = 0; i < 16; i++) E(WriteFile(h, p, M, out n, IntPtr.Zero)); }
        Vider(d); Thread.Sleep(3000); using (var q = O(@"\\.\PhysicalDrive" + disque, 0, 3, 0)) { var a = Compte(q); var w = Stopwatch.StartNew();
            using (var h = O(f, 0xC0000000, 3, 0)) for (int i = 0; i < 200; i++) { E(SetFilePointerEx(h, (long)r.Next(4096) * 4096, IntPtr.Zero, 0)); E(WriteFile(h, p, 4096, out n, IntPtr.Zero)); E(FlushFileBuffers(h)); }
            double t = w.Elapsed.TotalMilliseconds; var z = Compte(q); DeleteFile(f); return string.Format("{0:0.0} ecritures et {1:0} octets par vidage, {2:0.00} ms", (z[1] - a[1]) / 200.0, (z[0] - a[0]) / 200.0, t / 200); }
    }
    public static string Branchement(int disque) {
        int n; var o = new byte[8]; string s;
        using (var h = O(@"\\.\PhysicalDrive" + disque, 0x80000000, 3, 0)) {
            s = DeviceIoControl(h, 0x2D0C14, null, 0, o, 8, out n, IntPtr.Zero) ? "MediaRemovable " + o[4] + ", MediaHotplug " + o[5] + ", DeviceHotplug " + o[6] + ", WriteCacheEnableOverride " + o[7] : "hotplug : erreur " + Marshal.GetLastWin32Error();
            var c = new byte[24]; s += DeviceIoControl(h, 0x740D4, null, 0, c, 24, out n, IntPtr.Zero) ? " ; cache d'ecriture du disque " + c[8] : " ; cache : erreur " + Marshal.GetLastWin32Error();
            var i = new byte[12]; i[0] = 4; var k = new byte[28]; if (DeviceIoControl(h, 0x2D1400, i, 12, k, 28, out n, IntPtr.Zero)) s += string.Format(" ; WriteCacheEnabled {0}, WriteThroughSupported {1}, FlushCacheSupported {2}", BitConverter.ToInt32(k, 12), BitConverter.ToInt32(k, 20), k[24]);
            else s += " ; propriete du cache : erreur " + Marshal.GetLastWin32Error();
        }
        return s;
    }
    public static string Declarer(int disque, byte rapide = 1) {
        int n; var o = new byte[] { 8, 0, 0, 0, 0, 0, rapide, 0 }; using (var h = O(@"\\.\PhysicalDrive" + disque, 0xC0000000, 3, 0)) return DeviceIoControl(h, 0x2DCC18, o, 8, null, 0, out n, IntPtr.Zero) ? "fait" : "erreur " + Marshal.GetLastWin32Error();
    }
}
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Prog(IntPtr c, uint p);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate uint Fn(ref Req r);
    static Prog oui = (c, p) => 1;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = "Vitesse", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
New-Item -ItemType Directory C:\essai -Force | Out-Null
$w = Get-CimInstance Win32_OperatingSystem; $u = Get-CimInstance Win32_Processor | Select-Object -First 1
Note "$($w.Caption) $($w.Version) ; $($u.Name), $((Get-CimInstance Win32_ComputerSystem).NumberOfLogicalProcessors) coeurs, $([int]($w.TotalVisibleMemorySize/1MB)) Go ; mode $Mode"
Get-PhysicalDisk | ForEach-Object { Note "   disque de la machine : $($_.FriendlyName) $($_.MediaType) $($_.BusType) $([int]($_.Size/1GB)) Go" }
Get-Volume | Where-Object DriveLetter | ForEach-Object { Note "   $($_.DriveLetter): $($_.FileSystem) libre $([int]($_.SizeRemaining/1GB)) Go" }
Import-Certificate "$Pilote\essai.cer" -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
Import-Certificate "$Pilote\essai.cer" -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
. "$Kit\poser.ps1"; Push-Location "$Pilote\pilote"; Suivre @(Commandes '## Install' '### ')[0, 1]; Pop-Location     # le driver et son journal seuls, sans verificateur
if ((sc.exe query apfshfsd | Out-String) -notmatch 'RUNNING') { Note 'ARRET pilote non charge'; exit 1 }
try { Set-MpPreference -DisableRealtimeMonitoring $true -ErrorAction Stop; Note '   antivirus arrete' } catch { Note '   antivirus : deja absent ou non modifiable' }
$ou = if ((Get-Volume -DriveLetter D -ErrorAction SilentlyContinue).SizeRemaining -gt 8GB) { 'D:\v.vhdx' } else { 'C:\essai\v.vhdx' }
@("create vdisk file=$ou maximum=3072 type=fixed", 'attach vdisk', 'convert gpt', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null
$k = (Get-Partition -DriveLetter V).DiskNumber; Note "   disque d'essai : $ou, 3 Go, PhysicalDrive$k ; $([V]::Branchement($k))"
if ($Mode -eq 'usb') { Note "   declare 'Suppression rapide' : $([V]::Declarer($k, 1)) ; $([V]::Branchement($k))" }
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
$tous = 'NTFS', 'FAT32', 'exFAT', 'APFS', 'HFS+ journaled', 'HFS+', 'HFS'; $rate = 0
function Formater($n) {
    if ($n -in 'NTFS', 'FAT32', 'exFAT') { $null = cmd /c "format V: /fs:$n /q /y /v:Vitesse 2>&1"; $r = $LASTEXITCODE } else { $r = [Fmt]::Faire($dll, '\??\V:', $n) }
    Start-Sleep 1; $t = (Get-CimInstance Win32_LogicalDisk -Filter "DeviceID='V:'").FileSystem
    if ($r -ne 0) { Note "ECHEC formatage $n : $r"; $script:rate++ }; $t
}

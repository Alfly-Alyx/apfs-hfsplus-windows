# Dans la machine d'essai de vm/echange.py : driver en place, puis de quoi formater, ecrire sans arret par des acces deja ouverts, et verifier.
$script:depuis = Get-Date; $dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
if (-not (Get-Service apfshfsd -ErrorAction SilentlyContinue)) {
    Import-Certificate "$Kit\essai.cer" -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    verifier /volatile /flags 0x9BB /adddriver apfshfsd.sys | Out-Null
    . "$Kit\poser.ps1"; Push-Location "$Kit\pilote"; Suivre @(Commandes '## Install' '### ')[0, 1]; Pop-Location
}
Add-Type @'
using System; using System.IO; using System.Text; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Ech {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long o, IntPtr n, uint m);
    [DllImport("kernel32", SetLastError = true)] static extern bool FlushFileBuffers(SafeFileHandle h);
    [DllImport("kernel32", SetLastError = true)] static extern IntPtr CreateFileMapping(SafeFileHandle h, IntPtr a, uint p, uint hi, uint lo, string n);
    [DllImport("kernel32", SetLastError = true)] static extern IntPtr MapViewOfFile(IntPtr h, uint a, uint hi, uint lo, IntPtr n);
    [DllImport("kernel32", SetLastError = true)] static extern bool FlushViewOfFile(IntPtr v, IntPtr n);
    [DllImport("kernel32")] static extern bool UnmapViewOfFile(IntPtr v);
    [DllImport("kernel32")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32")] static extern IntPtr VirtualAlloc(IntPtr a, IntPtr s, uint t, uint p);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    public static uint Formater(string dll, string vol, string fs) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = "Cle", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
    const int L = 1 << 20;
    /* Chaque secteur commence par la marque du disque, le fichier et un numero : un secteur egare se reconnait. */
    static byte[] Bloc(string marque, int fichier, int tour) {
        var b = new byte[L]; new Random(fichier * 1000 + tour).NextBytes(b);
        for (int i = 0; i < L; i += 512) Encoding.ASCII.GetBytes((marque + " " + fichier + " " + tour + " " + i / 512 + "                ").Substring(0, 32)).CopyTo(b, i);
        return b;
    }
    public static string Garnir(string d, string marque, int n) { for (int i = 0; i < n; i++) File.WriteAllBytes(d + "\\" + marque + "-base" + i + ".bin", Bloc(marque, i, 0)); return "garni"; }
    public static string Verifier(string d, string marque, int n) {
        int bons = 0; string faux = "";
        for (int i = 0; i < n; i++) try {
            var a = File.ReadAllBytes(d + "\\" + marque + "-base" + i + ".bin"); var b = Bloc(marque, i, 0); int k = 0; while (k < a.Length && k < L && a[k] == b[k]) k++;
            if (k == L && a.Length == L) bons++; else faux += " " + i + ": different a " + k;
        } catch (Exception e) { faux += " " + i + ": " + e.Message; }
        return bons + "/" + n + faux;
    }
    /* Verrouille, demonte, ejecte. */
    public static string Ejecter(string d) {
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            int n; bool ok = false; if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
            for (int i = 0; i < 40 && !ok; i++) { ok = DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero); if (!ok) Thread.Sleep(250); }
            string r = ok ? "" : "verrou " + Marshal.GetLastWin32Error() + " ";
            if (!DeviceIoControl(h, 0x90020, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero)) r += "demontage " + Marshal.GetLastWin32Error() + " ";
            FlushFileBuffers(h);
            if (!DeviceIoControl(h, 0x2D4808, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero)) r += "ejection " + Marshal.GetLastWin32Error();
            return r == "" ? "ejecte" : r;
        }
    }
    static volatile bool fin; static Thread[] fils; static long[] bons = new long[4], refus = new long[4], apres = new long[4]; static int[] code = new int[4];
    static void Compter(int k, bool ok) { int e = Marshal.GetLastWin32Error(); if (ok) { bons[k]++; if (refus[k] > 0) apres[k]++; } else { refus[k]++; code[k] = e; Thread.Sleep(5); } }
    /* 0 ordinaire ; 1 ordinaire, vide a chaque fois ; 2 sans cache ; 3 projection. Tout passe par des acces ouverts avant le remplacement. */
    public static string Commencer(string d, string marque) {
        fin = false; fils = new Thread[4]; Array.Clear(bons, 0, 4); Array.Clear(refus, 0, 4); Array.Clear(apres, 0, 4); Array.Clear(code, 0, 4);
        for (int i = 0; i < 4; i++) {
            int k = i; var h = CreateFile(d + "\\" + marque + "-w" + k + ".bin", 0xC0000000, 7, IntPtr.Zero, 2, k == 2 ? 0x20000000u : 0x80u, IntPtr.Zero);
            if (h.IsInvalid) return "ouverture " + k + " : " + Marshal.GetLastWin32Error();
            fils[k] = new Thread(() => { using (h) if (k == 3) Projeter(h, marque); else Ecrire(h, k, marque); }); fils[k].IsBackground = true;
        }
        foreach (var f in fils) f.Start(); return "commence";
    }
    static void Ecrire(SafeFileHandle h, int k, string marque) {
        IntPtr p = VirtualAlloc(IntPtr.Zero, (IntPtr)L, 0x3000, 4); int n;
        for (int t = 1; !fin; t++) {
            Marshal.Copy(Bloc(marque, 100 + k, t), 0, p, L); SetFilePointerEx(h, (long)(t % 12) * L, IntPtr.Zero, 0);      /* grandit, puis repasse sur place */
            Compter(k, WriteFile(h, p, L, out n, IntPtr.Zero)); if (k == 1) Compter(k, FlushFileBuffers(h));
        }
    }
    [System.Runtime.ExceptionServices.HandleProcessCorruptedStateExceptions, System.Security.SecurityCritical]
    static void Projeter(SafeFileHandle h, string marque) {
        IntPtr m = CreateFileMapping(h, IntPtr.Zero, 4, 0, 8 * L, null), v = m == IntPtr.Zero ? IntPtr.Zero : MapViewOfFile(m, 2, 0, 0, IntPtr.Zero);
        if (v == IntPtr.Zero) { Compter(3, false); return; }
        for (int t = 1; !fin; t++) try { Marshal.Copy(Bloc(marque, 103, t), 0, v + t % 8 * L, L); Compter(3, FlushViewOfFile(v, (IntPtr)(8 * L))); } catch (Exception) { refus[3]++; code[3] = -6; Thread.Sleep(5); }
        UnmapViewOfFile(v); CloseHandle(m);
    }
    public static string Arreter() {
        fin = true; int bloques = 0; var w = System.Diagnostics.Stopwatch.StartNew(); foreach (var f in fils) if (!f.Join(60000)) bloques++;
        string r = ""; for (int k = 0; k < 4; k++) r += (k > 0 ? ", " : "") + bons[k] + "/" + refus[k] + " (" + code[k] + ", " + apres[k] + " reussies apres)";
        return "BLOQUES " + bloques + ", arret en " + w.ElapsedMilliseconds + " ms, reussies/refusees : " + r;
    }
}
'@
function Lettre {       # la partition du lecteur amovible, toujours U:
    for ($i = 0; $i -lt 80; $i++) {
        Update-HostStorageCache -ErrorAction SilentlyContinue
        $p = Get-Disk -ErrorAction SilentlyContinue | Where-Object BusType -eq 'USB' | Get-Partition -ErrorAction SilentlyContinue | Select-Object -First 1
        if ("$($p.DriveLetter)" -eq 'U') { return 'U:' }
        if ($p) { Set-Partition -DiskNumber $p.DiskNumber -PartitionNumber $p.PartitionNumber -NewDriveLetter U -ErrorAction SilentlyContinue }; Start-Sleep -Milliseconds 250
    }
    "ABSENT $((Get-Disk | Where-Object BusType -eq 'USB' | Out-String) -replace '\s+', ' ') $((Get-Volume | Out-String) -replace '\s+', ' ')"
}
function Formater($n) {
    if ($n -eq 'NTFS') { $null = cmd /c "format U: /fs:NTFS /q /y /v:Cle 2>&1"; $r = $LASTEXITCODE } else { $r = [Ech]::Formater($dll, '\??\U:', $n) }
    "formatage $r, $((Get-CimInstance Win32_LogicalDisk -Filter "DeviceID='U:'").FileSystem)"
}
function Controler($n) {
    if ($n -eq 'NTFS') { $x = (chkdsk U: 2>&1 | Out-String) } else { $x = (& "$Kit\apfshfs-disk.exe" U: /C 2>&1 | Out-String) }
    if ($LASTEXITCODE) { "$LASTEXITCODE : $($x -replace '\s+', ' ')" } else { 'SAIN' }
}
function Arrets { @(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -ErrorAction SilentlyContinue).Count }
'outils prets'

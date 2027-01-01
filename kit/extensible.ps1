# Ecritures brutes, sans systeme de fichiers ni driver, sur des disques virtuels extensibles neufs : quel ordre et quelles tailles les ralentissent ?
param([string]$Kit)
. "$Kit\commun.ps1"
Add-Type @'
using System; using System.Diagnostics; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Jet {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, IntPtr b, int n, out int w, ref NativeOverlapped o);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32")] static extern IntPtr VirtualAlloc(IntPtr a, IntPtr n, int t, int p);
    static long[] Hote() { int n; var b = new byte[256]; using (var h = CreateFile(@"\\.\C:", 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(h, 0x70020, null, 0, b, 256, out n, IntPtr.Zero) ? new long[] { BitConverter.ToInt64(b, 8), BitConverter.ToUInt32(b, 44) } : new long[] { 0, 0 }; }
    /* tail : multiple des longueurs ; unit : multiple des debuts. sens -1 : du plus loin au plus pres. */
    public static string Faire(string disque, int fils, int tail, int unit, int sens, int nombre) {
        var r = new Random(7); var off = new long[nombre]; var len = new int[nombre]; long at = 1 << 20, total = 0; string err = "";
        for (int i = 0; i < nombre; i++) { len[i] = (r.Next(200000) + tail) / tail * tail; off[i] = at; at = (at + len[i] + unit - 1) / unit * unit; total += len[i]; }
        IntPtr b = VirtualAlloc(IntPtr.Zero, (IntPtr)(1 << 20), 0x3000, 4); var alea = new byte[1 << 20]; r.NextBytes(alea); Marshal.Copy(alea, 0, b, alea.Length);
        int next = 0; var t = new Thread[fils]; var avant = Hote(); var m = Stopwatch.StartNew();
        for (int k = 0; k < fils; k++) { t[k] = new Thread(() => { using (var h = CreateFile(disque, 0xC0000000, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) for (int i; (i = Interlocked.Increment(ref next) - 1) < nombre; ) {
            int j = sens > 0 ? i : nombre - 1 - i, w; var o = new NativeOverlapped(); o.OffsetLow = (int)off[j]; o.OffsetHigh = (int)(off[j] >> 32);
            if (!WriteFile(h, b, len[j], out w, ref o) || w != len[j]) { err = " ERREUR " + Marshal.GetLastWin32Error(); return; } } }); t[k].Start(); }
        foreach (var x in t) x.Join(); double s = m.Elapsed.TotalSeconds; Thread.Sleep(300); var apres = Hote();
        return string.Format("{0:n1} s, {1:n0} Mo/s ; hote : {2:n2} octets ecrits par octet, {3:n2} ecritures par ecriture{4}", s, total / s / 1e6, (apres[0] - avant[0]) / (double)total, (apres[1] - avant[1]) / (double)nombre, err);
    }
}
'@
$cas = @(
    @('expandable', 1, 4096, 4096, 1, 'une a la fois, longueurs de 4 Kio'), @('expandable', 1, 512, 4096, 1, 'une a la fois, longueurs de 512'),
    @('expandable', 8, 4096, 4096, 1, 'huit a la fois, longueurs de 4 Kio'), @('expandable', 8, 512, 4096, 1, 'huit a la fois, longueurs de 512'),
    @('expandable', 2, 4096, 4096, 1, 'deux a la fois, longueurs de 4 Kio'), @('expandable', 8, 4096, 65536, 1, 'huit a la fois, debuts de 64 Kio'),
    @('expandable', 8, 4096, 4096, -1, 'huit a la fois, en reculant'), @('fixed', 8, 512, 4096, 1, 'fixe, huit a la fois, longueurs de 512'))
foreach ($tour in 1, 2) { foreach ($c in $cas) {
    $n = 'brut'; "create vdisk file=C:\essai\$n.vhdx maximum=3000 type=$($c[0])`nattach vdisk" | Set-Content C:\essai\n.txt -Encoding ascii; $null = diskpart /s C:\essai\n.txt
    $x = (Get-DiskImage "C:\essai\$n.vhdx").Number; Start-Sleep 1
    Note ("{0}, {1} : {2}" -f $c[0], $c[5], [Jet]::Faire("\\.\PhysicalDrive$x", $c[1], $c[2], $c[3], $c[4], 3000))
    if ($c[0] -ne 'fixed') { Note ("   memes places, deja allouees : {0}" -f [Jet]::Faire("\\.\PhysicalDrive$x", $c[1], $c[2], $c[3], $c[4], 3000)) }
    Disque $n 'detach vdisk' | Out-Null; Remove-Item C:\essai\$n.vhdx
} }
Note "FIN : $script:rate echec(s)"
exit 0

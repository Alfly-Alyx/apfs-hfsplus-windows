# Fichier encore ouvert, qui grandit par blocs de 64 Kio : vitesse, puis ce qui reste si le disque disparait entre deux ecritures (copie brute des
# secteurs, comme retrait.ps1). Regle interne, puis "Suppression rapide". Mesure seulement : aucun seuil, sauf un contenu faux.
param([string]$Kit, [int]$Tours = 3)
. "$Kit\vitesse-commun.ps1"
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Diagnostics; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class G {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint c, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, IntPtr b, int n, out int r, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int n, out int r, IntPtr o);
    [DllImport("kernel32")] static extern IntPtr VirtualAlloc(IntPtr a, IntPtr s, uint t, uint p);
    [DllImport("kernel32")] static extern bool VirtualFree(IntPtr a, IntPtr s, uint t);
    const int B = 65536;
    static void E(bool ok) { if (!ok) throw new IOException("erreur " + Marshal.GetLastWin32Error()); }
    static byte[] Bloc(int k) { var b = new byte[B]; for (int i = 0; i < B; i++) b[i] = (byte)(1 + (i / 7 + k * 31) % 255); return b; }
    static SafeFileHandle O(string n, uint a, uint c, uint f) { var h = CreateFile(n, a, 3, IntPtr.Zero, c, f, IntPtr.Zero); E(!h.IsInvalid); return h; }
    public static string Vitesse(string f, int blocs) { int n; var b = Bloc(0); var w = Stopwatch.StartNew(); using (var h = O(f, 0xC0000000, 2, 0)) for (int k = 0; k < blocs; k++) E(WriteFile(h, b, B, out n, IntPtr.Zero)); double t = w.Elapsed.TotalSeconds; File.Delete(f); return string.Format("{0:0}", blocs / 16.0 / t); }
    public static string Photo(string f, int disque, int taille, int blocs, string image) {
        int n; IntPtr q = VirtualAlloc(IntPtr.Zero, (IntPtr)taille, 0x3000, 4); var z = new byte[taille]; Marshal.Copy(z, 0, q, taille); string r;
        using (var d = O(@"\\.\PhysicalDrive" + disque, 0x80000000, 3, 0x20000000)) using (var h = O(f, 0xC0000000, 2, 0)) {
            var w = Stopwatch.StartNew(); for (int k = 0; k < blocs; k++) E(WriteFile(h, Bloc(k), B, out n, IntPtr.Zero)); r = string.Format("{0:0} ms", w.Elapsed.TotalMilliseconds);
            for (int k = 0; k < taille; k += 4 << 20) E(ReadFile(d, (IntPtr)((long)q + k), Math.Min(4 << 20, taille - k), out n, IntPtr.Zero));
        }
        Marshal.Copy(q, z, 0, taille); VirtualFree(q, IntPtr.Zero, 0x8000); File.WriteAllBytes(image, z); return r;
    }
    public static string Relire(string f) {
        if (!File.Exists(f)) return "absent"; var b = File.ReadAllBytes(f); int bons = 0, faux = 0;
        for (int k = 0; k * B < b.Length; k++) { var c = Bloc(k); bool ok = true; for (int i = 0; i < B && ok; i++) ok = k * B + i < b.Length && b[k * B + i] == c[i]; if (ok) bons++; else faux++; }
        return bons + " bons" + (faux > 0 ? ", " + faux + " faux" : "");
    }
}
'@
$vhd = $ou -replace 'v\.vhdx$', 'r.vhd'; $image = "$vhd.brut"; $taille = 96MB
@("select vdisk file=$ou", 'detach vdisk', "create vdisk file=$vhd maximum=96 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V') | Set-Content C:\essai\p.txt -Encoding ascii
$sortie = diskpart /s C:\essai\p.txt; if (-not (Test-Path V:\)) { Note "ARRET disque absent : $($sortie -join ' ')"; exit 1 }
@("select vdisk file=$vhd", 'detach vdisk') | Set-Content C:\essai\l.txt -Encoding ascii
@("select vdisk file=$vhd", 'attach vdisk') | Set-Content C:\essai\a.txt -Encoding ascii
function Rattacher($Image) {
    if ($Image) { $null = diskpart /s C:\essai\l.txt; [V]::Remettre($Image, $vhd) }
    for ($q = 0; $q -lt 5 -and -not (Test-Path V:\); $q++) { $null = diskpart /s C:\essai\a.txt; for ($t = 0; $t -lt 20 -and -not (Test-Path V:\); $t++) { Start-Sleep -Milliseconds 250 } }
    (Get-Partition -DriveLetter V).DiskNumber
}
foreach ($regle in 'interne', 'usb') {
    foreach ($n in $tous) {
        $null = Formater $n; $nous = $n -notin 'NTFS', 'FAT32', 'exFAT'
        try {
            $k = Rattacher; $null = [V]::Declarer($k, $(if ($regle -eq 'usb') { 1 } else { 0 })); [V]::Froid('V:')
            $v = @(1..5 | ForEach-Object { [int][G]::Vitesse('V:\v', 512) }) | Sort-Object; $d = @()
            for ($t = 0; $t -lt $Tours; $t++) {
                $k = Rattacher; $null = [V]::Declarer($k, $(if ($regle -eq 'usb') { 1 } else { 0 })); [V]::Froid('V:')
                $r = [G]::Photo('V:\g', $k, $taille, 128, $image); $k = Rattacher $image; $x = [G]::Relire('V:\g'); $d += "$x ($r)"; if ($nous -and $x -match 'faux') { $rate++ }
                Remove-Item V:\g -ErrorAction SilentlyContinue
            }
            Note "G|$regle|$n|$($v[2]) Mo/s ($($v[0])-$($v[4]))|sur 128 blocs ecrits : $($d -join ' ; ')"
        } catch { Note "G|$regle|$n|EXCEPTION $($_.Exception.Message)"; $rate++; $null = Rattacher }
        if ($nous) { $p = Start-Process "$Kit\apfshfs-disk.exe" 'V: /C' -PassThru -Wait -WindowStyle Hidden; if ($p.ExitCode) { $rate++ }; Note "   $n, verification du volume : code $($p.ExitCode)" }
    }
}
Note "FIN : $rate echec(s)"; exit [Math]::Min($rate, 1)

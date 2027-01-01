# Commun aux essais de changement de taille (taille*.ps1). Apres commun.ps1.
Add-Type @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class T {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Format(string dll, string vol, string fs) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = "Essai", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    public static string Io(string ou, uint code, byte[] i) { int n; var o = new byte[64]; using (var h = CreateFile(ou, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); return DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, 64, out n, IntPtr.Zero) ? "fait " + BitConverter.ToInt64(o, 0) : "erreur " + Marshal.GetLastWin32Error(); } }
    /* IOCTL_DISK_GROW_PARTITION : tant d'octets, meme negatif */
    public static string Pousser(int disque, int partition, long de) { var b = new byte[16]; b[0] = (byte)partition; BitConverter.GetBytes(de).CopyTo(b, 8); return Io(@"\\.\PhysicalDrive" + disque, 0x7C0D0, b); }
    /* Les trois copies des cles de BitLocker, lues sur le disque physique : place, puis empreinte de 64 Kio ; HORS si l'une depasse la partition. */
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long a, IntPtr r, uint m);
    static byte[] Lire(SafeFileHandle h, long a, int l) { var b = new byte[l]; int n; if (!SetFilePointerEx(h, a, IntPtr.Zero, 0) || !ReadFile(h, b, l, out n, IntPtr.Zero) || n != l) throw new Exception("lecture " + a + " : " + Marshal.GetLastWin32Error()); return b; }
    public static string Copies(string d) {
        int n; var x = new byte[32];
        using (var v = CreateFile(@"\\.\" + d, 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (!DeviceIoControl(v, 0x560000, null, 0, x, 32, out n, IntPtr.Zero)) return "etendue " + Marshal.GetLastWin32Error();
        long debut = BitConverter.ToInt64(x, 16), taille = BitConverter.ToInt64(x, 24); string r = "";
        using (var h = CreateFile(@"\\.\PhysicalDrive" + BitConverter.ToInt32(x, 8), 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            var s = Lire(h, debut, 4096); if (System.Text.Encoding.ASCII.GetString(s, 3, 8) != "-FVE-FS-") return "pas BitLocker";
            for (int i = 0; i < 3; i++) {
                long a = BitConverter.ToInt64(s, 176 + 8 * i); if (a <= 0 || a + 65536 > taille) { r += a + " HORS "; continue; }
                var b = Lire(h, debut + a, 65536);
                using (var m = System.Security.Cryptography.SHA256.Create()) r += a + (System.Text.Encoding.ASCII.GetString(b, 0, 8) == "-FVE-FS-" ? "=" : " SANS MARQUE ") + BitConverter.ToString(m.ComputeHash(b), 0, 8).Replace("-", "") + "(" + BitConverter.ToUInt16(b, 12) + "/" + BitConverter.ToUInt16(b, 14) + " " + BitConverter.ToInt64(b, 16) + ") ";
            }
        }
        return r.Trim();
    }
    /* Pages de 4 Kio de tout le disque physique, hors partitions comprises, ou la marque se lit en clair : avant la fin de la partition, apres. */
    static long[] Ou(string d, out int disque) {
        int n; var x = new byte[32]; disque = -1;
        using (var v = CreateFile(@"\\.\" + d, 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (!DeviceIoControl(v, 0x560000, null, 0, x, 32, out n, IntPtr.Zero)) throw new Exception("etendue " + Marshal.GetLastWin32Error());
        disque = BitConverter.ToInt32(x, 8); return new long[] { BitConverter.ToInt64(x, 16), BitConverter.ToInt64(x, 24) };
    }
    public static string EnClair(string d, string marque) {
        int k; var ou = Ou(d, out k); var m = System.Text.Encoding.ASCII.GetBytes(marque); long fin = ou[0] + ou[1], dans = 0, apres = 0, lu = 0; var b = new byte[1 << 20];
        using (var h = CreateFile(@"\\.\PhysicalDrive" + k, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
            int n; while (ReadFile(h, b, b.Length, out n, IntPtr.Zero) && n > 0) {
                for (int p = 0; p + 4096 <= n; p += 4096) for (int i = p; i + m.Length <= p + 4096; i++) if (b[i] == m[0]) { int j = 1; while (j < m.Length && b[i + j] == m[j]) j++; if (j == m.Length) { if (lu + p < fin) dans++; else apres++; break; } }
                lu += n;
            }
        }
        return dans + " " + apres + (lu < fin ? " LECTURE INCOMPLETE " + lu : "");
    }
    /* Octets non nuls apres la fin de la partition : la place liberee y garde ses anciennes donnees, qui doivent etre chiffrees. */
    public static long Reste(string d, long jusqua) {
        int k; var ou = Ou(d, out k); long a = ou[0] + ou[1], r = 0;
        using (var h = CreateFile(@"\\.\PhysicalDrive" + k, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) for (; a + 65536 <= ou[0] + jusqua; a += 65536) foreach (byte o in Lire(h, a, 65536)) if (o != 0) r++;
        return r;
    }
    public static string Taille(string d) { return Io(@"\\.\" + d, 0x7405C, null); }
}
'@
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $M = 1MB; $h = @{}; $mdp = @{}
function Neuf($d, $mo, $max, $style) {       # un disque, une partition
    $n = $d[0]
    @("create vdisk file=C:\essai\$n.vhdx maximum=$max type=expandable", 'attach vdisk', "convert $style", "create partition primary size=$mo", "assign letter=$n") | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
}
function Retrouver($d) {        # debranche, rebranche ; meme lettre
    $n = $d[0]; for ($i = 0; $i -lt 5 -and ($r = Disque $n 'detach vdisk') -notmatch 'successfully detached'; $i++) { Note "   $d pas debranche : $(($r -split "`n" | Select-Object -Last 3) -join ' ' -replace '\s+', ' ')"; Start-Sleep 1 }; Start-Sleep -Milliseconds 500; Disque $n 'attach vdisk' | Out-Null
    for ($i = 0; $i -lt 40 -and -not (Test-Path "$d\"); $i++) { Start-Sleep -Milliseconds 250 }
    if (-not (Test-Path "$d\")) { Disque $n @('select partition 1', "assign letter=$n noerr") | Out-Null; Start-Sleep 1 }
    Ouvrir $d
}
function Ouvrir($d) { if ($mdp[$d]) { for ($i = 0; $i -lt 10; $i++) { $r = [Cle]::Ouvrir("$d\", $mdp[$d]); if ($r -eq 'fait') { break }; Start-Sleep -Milliseconds 300 } } }
function Garder($d, $f, $o) { [IO.File]::WriteAllBytes("$d\$f", $o); $h["$d\$f"] = [Cle2]::Somme($o) }
Add-Type 'using System; using System.Security.Cryptography; public static class Cle2 { public static string Somme(byte[] b) { using (var s = SHA256.Create()) return BitConverter.ToString(s.ComputeHash(b)).Replace("-", ""); } }'
function Remplir($d, $nombre = 60) {
    foreach ($i in 1..$nombre) { Garder $d "f$i.bin" (Octets (50000 * $i) $i) }
    foreach ($i in (1..$nombre | Where-Object { $_ % 3 -eq 0 })) { Remove-Item "$d\f$i.bin"; $h.Remove("$d\f$i.bin") }     # des trous
    New-Item -ItemType Directory "$d\d" -Force | Out-Null; foreach ($i in 1..400) { Garder $d "d\p$i" (Octets ($i * 13) $i) }
}
function Encore($d, $g) { foreach ($i in 1..15) { Garder $d "n$g-$i.bin" (Octets (120000 * $i) ($g * 100 + $i)) }; foreach ($i in ($g)..($g + 20)) { Remove-Item "$d\d\p$i" -ErrorAction SilentlyContinue; $h.Remove("$d\d\p$i") } }
function Contenu($d) { $t = 0; $faux = 0; foreach ($f in @($h.Keys)) { if (-not $f.StartsWith($d)) { continue }; $t++; try { if ((Hache $f) -ne $h[$f]) { $faux++ } } catch { $faux++ } }; $tous = @(Get-ChildItem "$d\" -Recurse -File -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -notmatch 'bitlocker-reserve|IndexerVolumeGuid|WPSettings|^\.journal' -and $_.FullName -notmatch 'HFS\+ Private|System Volume Information.FVE2\.' }); $vus = $tous.Count; if ($vus -ne $t) { $script:trop = ($tous | Where-Object { -not $h.ContainsKey($_.FullName) } | Select-Object -First 5 -ExpandProperty FullName) -join ' ; '; if ($script:trop) { Note "   en trop : $script:trop" } }; "$faux faux, $($vus - $t) en trop" }
function Sain($d) { for ($t = 0; $t -lt 8; $t++) { Lancer "$Kit\apfshfs-disk.exe" "$d /C" | Out-Null; if ($script:sortie -notmatch 'in use by a program') { break }; Start-Sleep 1 }; $script:code }
function Partition($d) { [int64]((Get-Partition -DriveLetter $d[0]).Size) }
function Total($d) { try { [int64]([IO.DriveInfo]::new($d).TotalSize) } catch { 0 } }
# La commande du driver, comme on la tape. $couper : elle s'arrete net a cette ecriture, a moitie faite (version d'essai).
function Tailler($d, $taille, $couper) {
    $env:HFSP_COUPER = $couper; Lancer "$Kit\apfshfs-disk.exe" "$d /RESIZE:$taille" | ForEach-Object { Note $_ }; $env:HFSP_COUPER = $null
    $k = $script:code; Start-Sleep -Milliseconds 500; if ($couper) { Ouvrir $d }; $k
}
function Bon($d, $quoi, $mo) {      # tout ce qui doit etre vrai apres
    if ($mo) { Voir "$d $quoi : partition" { Partition $d } ([int64]$mo * $M); Voir "$d $quoi : volume" { [Math]::Abs((Total $d) - [int64]$mo * $M) -lt 2MB } }
    Voir "$d $quoi : contenu" { Contenu $d } '0 faux, 0 en trop'
    Voir "$d $quoi : pas annonce abime" { [Cle]::Sale($d) } 0
    Voir "$d $quoi : verification" { Sain $d } 0
}

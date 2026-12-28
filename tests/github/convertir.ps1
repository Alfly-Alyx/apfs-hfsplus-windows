# Chiffrer un volume APFS qui a deja un contenu, pendant qu'on s'en sert : fichiers ouverts, ecritures, verrouillage, debranchement en route, puis controle.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs, uint drapeaux) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = drapeaux, Volume = vol, FileSystem = fs, Label = "Non", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
Add-Type @'
using System; using System.IO; using System.Text; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Conv {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    public static int Lancer(string d, string mot) {
        var m = Encoding.UTF8.GetBytes(mot); var b = new byte[104 + m.Length]; var g = new byte[96]; System.Security.Cryptography.RandomNumberGenerator.Create().GetBytes(g); int n;
        BitConverter.GetBytes(1).CopyTo(b, 0); BitConverter.GetBytes(m.Length).CopyTo(b, 4); g.CopyTo(b, 8); m.CopyTo(b, 104);
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(h, 0x9285C, b, b.Length, null, 0, out n, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error();
    }
    public static string Etat(string d) {       /* volume phase faits total erreur */
        var o = new byte[32]; int n; using (var h = CreateFile(d + "\\", 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero))
            return DeviceIoControl(h, 0x92860, null, 0, o, 32, out n, IntPtr.Zero) ? BitConverter.ToInt32(o, 0) + " " + BitConverter.ToInt32(o, 4) + " " + BitConverter.ToInt64(o, 8) + " " + BitConverter.ToInt64(o, 16) + " " + BitConverter.ToInt32(o, 24).ToString("X") : "erreur " + Marshal.GetLastWin32Error();
    }
    /* Combien de fois ces 32 octets, alignes sur 512, se trouvent-ils sur le disque ? */
    public static long Traces(string d, byte[] quoi) {
        long r = 0; var b = new byte[1 << 20]; int m;
        using (var h = CreateFile(@"\\.\" + d, 0x80000000u, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero))
            for (long at = 0; SetFilePointerEx(h, at, IntPtr.Zero, 0) && ReadFile(h, b, b.Length, out m, IntPtr.Zero) && m > 0; at += m)
                for (int s = 0; s + 512 <= m; s += 512) { int k = 0; while (k < 32 && b[s + k] == quoi[k]) k++; if (k == 32) r++; }
        return r;
    }
}
'@
. Installer
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $m = "Zz9-$([guid]::NewGuid())"
@('create vdisk file=C:\essai\p.vhdx maximum=1220 type=expandable', 'attach vdisk', 'create partition primary size=1200', 'assign letter=P') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
Voir 'formater' { [Fmt]::Faire($dll, '\??\P:', 'APFS', 1) } 0
$marque = [byte[]](1..32 | ForEach-Object { 200 + $_ % 50 }); $h = @{}
function Ecrire($f, $n, $graine) { $b = Octets $n $graine; for ($k = 0; $k -lt $n - 512; $k += 65536) { $marque.CopyTo($b, $k) }; [IO.File]::WriteAllBytes($f, $b); $h[$f] = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)) -replace '-', '' }
function Faux { "$($h.Count) $(@($h.Keys | Where-Object { (Hache $_) -ne $h[$_] }).Count)" }
0..4 | ForEach-Object { New-Item -ItemType Directory "P:\d$_" | Out-Null }
1..150 | ForEach-Object { Ecrire "P:\d$($_ % 5)\$_.bin" (20000 * $_) $_ }; 1..400 | ForEach-Object { Ecrire "P:\d$($_ % 5)\p$_.txt" (300 + $_) (1000 + $_) }
Ecrire 'P:\efface.bin' 8000000 7; $h.Remove('P:\efface.bin'); Remove-Item 'P:\efface.bin'; Write-VolumeCache P
Voir 'traces en clair avant' { [Conv]::Traces('P:', $marque) -gt 1000 }
Voir 'mot de passe vide refuse' { [Conv]::Lancer('P:', '') } 87
$x = [IO.File]::Open('P:\d1\ouvert.bin', 'Create', 'ReadWrite', 'ReadWrite'); $x.Write((Octets 3000000 90), 0, 3000000); $x.Flush($true)
$y = [IO.File]::Open('P:\d0\150.bin', 'Open', 'Read', 'ReadWrite'); $null = $y.ReadByte()
$carte = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile('P:\d2\carte.bin', 'Create', [NullString]::Value, 4000000); $a = $carte.CreateViewAccessor()
Voir 'lancer le chiffrement' { [Conv]::Lancer('P:', $m) } 0; Voir 'en cours' { [Conv]::Etat('P:') -match '^1 ' }; Voir 'un second refuse' { [Conv]::Lancer('P:', $m) -ne 0 }
$t = [Diagnostics.Stopwatch]::StartNew(); $k = 0
while ($k -lt 12) { $k++
    0..970 | ForEach-Object { $a.Write($_ * 4096, [int]($_ + $k)) }
    $x.Position = 100000 * $k; $x.Write((Octets 70000 (500 + $k)), 0, 70000); if ($k % 3 -eq 0) { $x.Flush($true) }
    Ecrire "P:\d3\pendant$k.bin" (150000 * $k) (2000 + $k); Remove-Item "P:\d$($k % 5)\$k.bin"; $h.Remove("P:\d$($k % 5)\$k.bin")
    Rename-Item "P:\d$($k % 5)\$($k + 20).bin" "r$k.bin"; $h["P:\d$($k % 5)\r$k.bin"] = $h["P:\d$($k % 5)\$($k + 20).bin"]; $h.Remove("P:\d$($k % 5)\$($k + 20).bin")
    if ($k -in 3, 8) { Note "   $([Conv]::Etat('P:'))" }
}
Voir 'lu pendant le chiffrement' { (Faux) -replace '^\d+ ' } 0; Note "   $([Conv]::Etat('P:'))"
$x.Position = 0; $lu = [byte[]]::new(3000000); $null = $x.Read($lu, 0, 3000000); $x.Close(); $y.Close(); $a.Flush(); $a.Dispose(); $carte.Dispose()
$h['P:\d1\ouvert.bin'] = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($lu)) -replace '-', ''; $h['P:\d2\carte.bin'] = Hache 'P:\d2\carte.bin'
Voir 'fichier projete en memoire' { $b = [IO.File]::ReadAllBytes('P:\d2\carte.bin'); @(0..970 | Where-Object { [BitConverter]::ToInt32($b, $_ * 4096) -ne $_ + 12 }).Count } 0
function Etape { Note "   $([Conv]::Etat('P:'))" }
foreach ($tour in 1..4) {      # debranche en route, plusieurs fois
    Etape; Write-VolumeCache P; Disque 'p' 'detach vdisk' | Out-Null; Disque 'p' 'attach vdisk' | Out-Null; Start-Sleep 2
    Voir "debranche $tour : verrouille" { [Cle]::Etat('P:') } '1 0'
    Voir "debranche $tour : ouvert par le mot de passe" { [Cle]::Ouvrir('P:\', $m) } 'fait'; Voir "debranche $tour : contenu" { (Faux) -replace '^\d+ ' } 0
}
Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir 'sain en route' { $script:code } 0
for ($i = 0; $i -lt 180 -and [Conv]::Etat('P:') -notmatch '^0 '; $i++) { if ($i % 20 -eq 0) { Etape }; Start-Sleep 1 }
Voir 'fini' { [Conv]::Etat('P:') -match '^0 ' }; Voir 'contenu' { (Faux) -replace '^\d+ ' } 0; Write-VolumeCache P
Voir 'plus aucune trace en clair, fichier supprime compris' { [Conv]::Traces('P:', $marque) } 0
Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir 'sain a la fin' { $script:code } 0
Disque 'p' 'detach vdisk' | Out-Null; Disque 'p' 'attach vdisk' | Out-Null; Start-Sleep 2
Voir 'verrouille apres rebranchement' { [Cle]::Etat('P:') } '1 0'; Voir 'mauvais mot de passe' { [Cle]::Ouvrir('P:\', 'non') -ne 'fait' }; Voir 'ouvert' { [Cle]::Ouvrir('P:\', $m) } 'fait'; Voir 'contenu relu' { (Faux) -replace '^\d+ ' } 0
Disque 'p' 'detach vdisk' | Out-Null
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

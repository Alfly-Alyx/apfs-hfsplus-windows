# Duree du retrait d'un disque pendant qu'un programme y cree des fichiers sans arret : NTFS et HFS+, sur 20 Go et 2,5 To extensibles et 8 Go fixes, puis HFS+ chiffre de 2,5 To (kit de gros.ps1).
param([string]$Kit)
. "$Kit\commun.ps1"
function Racines { @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 2) }) }
cmd /c "copy /b `"$Kit\gros.tgz.*`" C:\essai\gros.tgz" | Out-Null; tar -xf C:\essai\gros.tgz -C C:\essai; $avant = Racines
. Poser
Add-Type @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Vd {
    [StructLayout(LayoutKind.Sequential)] struct T { public int d; public Guid g; }
    [DllImport("virtdisk", CharSet = CharSet.Unicode)] static extern int OpenVirtualDisk(ref T t, string p, int a, int f, IntPtr x, out SafeFileHandle h);
    [DllImport("virtdisk")] static extern int DetachVirtualDisk(SafeFileHandle h, int f, int x);
    public static string Retirer(string p) { var t = new T(); SafeFileHandle h; int e = OpenVirtualDisk(ref t, p, 0x40000, 0, IntPtr.Zero, out h); if (e != 0) return "ouverture " + e; using (h) return "retrait " + DetachVirtualDisk(h, 0, 0); }
}
public static class Pose {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    public static string Verrou(string v) { int n; using (var h = CreateFile(v, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); return DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero) ? "pris" : "erreur " + Marshal.GetLastWin32Error(); } }
}
'@
function Temps($quoi, [scriptblock]$b) { $m = [Diagnostics.Stopwatch]::StartNew(); $r = & $b; Note ("   {0} : {1:n1} s, {2}" -f $quoi, $m.Elapsed.TotalSeconds, "$r".Trim().Split("`n")[-1]) }
# Donnees au hasard : un disque virtuel extensible n'ecrit pas les zeros, mais un volume chiffre n'en produit jamais.
$ecrire = { param($d, $k) $null = New-Item -ItemType Directory "$d\vrac$k"; $r = New-Object Random $k; for ($i = 0; ; $i++) { $b = [byte[]]::new($r.Next(200000)); $r.NextBytes($b); [IO.File]::WriteAllBytes("$d\vrac$k\$i", $b); if ($i % 50 -eq 0) { [IO.File]::WriteAllText("C:\essai\compte", "$i") }; if ($i % 3 -eq 2) { [IO.File]::Delete("$d\vrac$k\$($i - 1)") } } }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern bool FreeLibrary(IntPtr h);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs) {
        var h = LoadLibrary(dll); var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(h, "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = "Essai", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); uint rc = f(ref r); FreeLibrary(h); return rc;
    }
}
'@
foreach ($c in @(('ntfs', 20000), ('ntfsgrand', 2600000), ('hfs', 20000), ('hfsgrand', 2600000), ('ntfsfixe', 8000), ('hfsfixe', 8000))) {
    $n = $c[0]; $f = if ($n -like 'ntfs*') { "format fs=ntfs quick`nassign`n" } else { "assign`n" }
    "create vdisk file=C:\essai\$n.vhdx maximum=$($c[1]) type=$(if ($n -like '*fixe') { 'fixed' } else { 'expandable' })`nattach vdisk`nconvert gpt`ncreate partition primary`n$f" | Set-Content C:\essai\n.txt -Encoding ascii; diskpart /s C:\essai\n.txt | Out-Null
    if ($n -like 'hfs*') { Start-Sleep 2; $l = @(Racines | Where-Object { $_ -notin $avant }); Voir "formater $n" { [Fmt]::Faire("$env:ProgramFiles\ApfsHfs\apfshfs-format.dll", "\??\$($l[0])", 'HFS+ journaled') } 0 }
    Disque $n 'detach vdisk' | Out-Null
}
# Une ligne toutes les 5 s : pages a ecrire dans le cache, debit et taille des ecritures du disque de l'essai.
$suivre = { while ($true) { $c = (Get-Counter '\Cache\Dirty Pages', '\PhysicalDisk(*)\Disk Write Bytes/sec', '\PhysicalDisk(*)\Avg. Disk Bytes/Write', '\PhysicalDisk(*)\Avg. Disk sec/Write' -SampleInterval 5 -ErrorAction SilentlyContinue).CounterSamples
    (Get-Date -Format HH:mm:ss) + (-join ($c | Where-Object { $_.InstanceName -ne '_total' -and $_.CookedValue } | ForEach-Object { ' {0}={1:g3}' -f (($_.Path -split '\\')[-1].Replace('avg. disk ', '').Replace('disk write ', '') + ' ' + $_.InstanceName).Trim(), $_.CookedValue })) | Add-Content C:\essai\suivi.txt } }
$suivi = Start-Job $suivre
foreach ($n in 'ntfs', 'ntfsgrand', 'ntfsfixe', 'hfs', 'hfsgrand', 'hfsfixe', 'gros') { foreach ($k in 0, 2) {
    Disque $n 'attach vdisk' | Out-Null
    for ($i = 0; $i -lt 60; $i++) { $l = @(Racines | Where-Object { $_ -notin $avant }); if ($l.Count) { break }; Start-Sleep -Milliseconds 500 }; $d = $l[0]; Start-Sleep 2
    if ($n -eq 'gros') { $null = [Cle]::Ouvrir("\\.\$d", 'fvde-TEST') }
    Note "== $n, $d, tour $k"; [IO.File]::WriteAllText('C:\essai\compte', '0'); $j = Start-Job $ecrire -ArgumentList $d, $k; Start-Sleep 6; Note "   fichiers crees avant : $([IO.File]::ReadAllText('C:\essai\compte'))"
    if ($k -lt 2) {
        Temps 'verrou demande' { [Pose]::Verrou("\\.\$d") }
        Temps 'diskpart, liste des volumes' { "list volume" | Set-Content C:\essai\l.txt -Encoding ascii; $null = diskpart /s C:\essai\l.txt; 'fait' }
        Temps 'retrait seul' { [Vd]::Retirer("C:\essai\$n.vhdx") }
    } else { Temps 'retrait par diskpart' { Disque $n 'detach vdisk' } }
    Get-Content C:\essai\suivi.txt -ErrorAction SilentlyContinue | ForEach-Object { "      $_" }; Clear-Content C:\essai\suivi.txt -ErrorAction SilentlyContinue
    Note "   fichiers crees : $([IO.File]::ReadAllText('C:\essai\compte')), etat $($j.State)"; Stop-Job $j; Remove-Job $j -Force; Start-Sleep 2
} }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

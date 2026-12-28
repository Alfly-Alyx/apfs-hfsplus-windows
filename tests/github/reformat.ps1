# Reformater nos volumes en NTFS et en FAT32 avec la commande format de Windows, puis revenir, de nombreuses fois : ce qui reste a fermer de
# l'ancien volume ne doit pas partir vers le nouveau (ecran bleu dans Ntfs.sys constate avec un autre driver).
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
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
. Installer
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
$l = [ordered]@{ 'P:' = 'APFS'; 'Q:' = 'HFS+ journaled'; 'R:' = 'HFS' }
@('create vdisk file=C:\essai\t.vhdx maximum=640 type=expandable', 'attach vdisk') + ($l.Keys | ForEach-Object { 'create partition primary size=200'; "assign letter=$($_[0])" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
function Systeme($d) { ([IO.DriveInfo]$d).DriveFormat }
# Des fichiers dans le cache, un autre projete en memoire, des dossiers lus : tout ce que Windows garde ouvert apres nous.
function Garnir($d, $graine) {
    1..3 | ForEach-Object { New-Item -ItemType Directory "$d\d$_\e" -Force | Out-Null }
    1..30 | ForEach-Object { [IO.File]::WriteAllBytes("$d\d$(1 + $_ % 3)\$_.bin", (Octets (3000 * $_) ($graine + $_))) }
    $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile("$d\carte.bin", 'Create', [NullString]::Value, 300000); $a = $m.CreateViewAccessor(); 0..70 | ForEach-Object { $a.Write($_ * 4096, [int]$_) }; $a.Dispose(); $m.Dispose()
    1..3 | ForEach-Object { [IO.Directory]::GetFileSystemEntries("$d\d$_", '*', 'AllDirectories') } | Measure-Object | ForEach-Object Count
}
function Bons($d, $graine) { $n = 0; 1..30 | ForEach-Object { $b = Octets (3000 * $_) ($graine + $_); if ([Linq.Enumerable]::SequenceEqual([IO.File]::ReadAllBytes("$d\d$(1 + $_ % 3)\$_.bin"), $b)) { $n++ } }; $n }
function Windows($d, $fs) {
    $o = (& C:\Windows\System32\format.com $d "/fs:$fs" /q /y /x /v:Essai 2>&1) -join ' '; $c = $LASTEXITCODE; if ($c) { Note "   $($o -replace '\s+', ' ')" }; $c
}
$tours = 8
foreach ($d in $l.Keys) {
    foreach ($tour in 1..$tours) {
        $faux = @(); $ouverts = @()
        foreach ($fs in 'NTFS', 'FAT32') {
            $rc = [Fmt]::Faire($dll, "\??\$d", $l[$d]); if ($rc) { $faux += "notre format : $rc" }
            if ((Garnir $d $tour) -ne 33) { $faux += 'contenu' }
            if ((Bons $d $tour) -ne 30) { $faux += 'relu chez nous' }
            # Un tour sur deux, un fichier et un dossier restent ouverts : format les ferme de force, leur fermeture arrive apres.
            if ($tour % 2) { $x = [IO.File]::Open("$d\ouvert.bin", 'Create'); $x.Write((Octets 9000 1), 0, 9000); $ouverts += $x; $y = [IO.File]::Open("$d\d1\3.bin", 'Open', 'Read', 'ReadWrite'); $null = $y.ReadByte(); $ouverts += $y }
            $rc = Windows $d $fs; if ($rc -or (Systeme $d) -ne $fs) { $faux += "$fs : $rc $(Systeme $d)" }
            if ((Garnir $d (100 + $tour)) -ne 33) { $faux += "contenu $fs" }
            foreach ($x in $ouverts) { try { $x.Dispose() } catch { } }; $ouverts = @(); [GC]::Collect()
            if ((Bons $d (100 + $tour)) -ne 30) { $faux += "relu en $fs" }
        }
        Voir "$($l[$d]), tour $tour : NTFS, FAT32 et retour" { $faux -join ' ; ' } ''
    }
}
Note '== a la suite, sans attendre'
foreach ($k in 1..10) { foreach ($d in $l.Keys) {
    $r = "$([Fmt]::Faire($dll, "\??\$d", $l[$d]))"; [IO.File]::WriteAllText("$d\a.txt", 'a'); $r += " $(Windows $d $(if ($k % 2) { 'NTFS' } else { 'FAT32' }))"; [IO.File]::WriteAllText("$d\b.txt", 'b')
    if ($r -ne '0 0') { Voir "$d $k" { $r } '0 0' } } }
Voir 'machine toujours debout' { (sc.exe query apfshfsd | Out-String) -match 'RUNNING' }
Voir 'aucun ecran bleu' { @(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -ErrorAction SilentlyContinue).Count } 0
Disque 't' 'detach vdisk' | Out-Null
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

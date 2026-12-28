# L'installateur et VolFormat : absent, plus ancien, identique, plus recent, sans reseau ; puis le vrai chkdsk, et la desinstallation.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
$vf = "$env:ProgramFiles\VolFormat"; $cle = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\VolFormat'; $formats = 'HKLM:\SOFTWARE\VolFormat\FileSystems'; $hosts = 'C:\Windows\System32\drivers\etc\hosts'
$voulue = [regex]::Match((Get-Content "$Kit\volformat.ps1" -Raw), "version = '([\d.]+)'").Groups[1].Value
function Sha($b) { [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)) -replace '-', '' }
function Version { (Get-ItemProperty $cle -ErrorAction SilentlyContinue).DisplayVersion }
function Empreinte($f) { if (Test-Path $f) { "$(Hache $f) $((Get-Item $f).LastWriteTimeUtc.Ticks)" } else { 'absent' } }
function Nous { $p = Start-Process "$Kit\ApfsHfs-setup.exe" '/S' -PassThru -Wait; "$($p.ExitCode) $(@(Get-ChildItem $formats -ErrorAction SilentlyContinue).Count)" }     # code, formats ajoutes a VolFormat
function Ancienne($v, $sha) {
    $f = "C:\essai\vf-$v.exe"; Invoke-WebRequest "https://github.com/Alfly-Alyx/VolFormat/releases/download/v$v/VolFormat-setup.exe" -UseBasicParsing -OutFile $f
    Voir "VolFormat $v telecharge" { (Hache $f) -eq $sha }; Start-Process $f '/S' -Wait; Voir "VolFormat $v en place" { Version } $v
}
function SansVolFormat {
    $u = (Get-ItemProperty $cle).UninstallString.Trim('"'); Start-Process $u '/S' -Wait
    for ($i = 0; $i -lt 40 -and ((Version) -or (Test-Path "$vf\VolFormat.exe")); $i++) { Start-Sleep -Milliseconds 500 }; Voir 'VolFormat retire' { "$(Version)$(Test-Path "$vf\VolFormat.exe")" } 'False'
}
[Net.ServicePointManager]::SecurityProtocol = 'Tls12'; $ProgressPreference = 'SilentlyContinue'
Note "== absent, attendu $voulue"
Voir 'machine sans VolFormat' { "$(Version)" } ''
. Installer
Voir 'VolFormat installe' { "$(Version) $(Test-Path "$vf\VolFormat.exe") $(@(Get-ChildItem $formats).Count)" } "$voulue True 7"
Voir 'module commun de chkdsk en place' { Test-Path C:\Windows\System32\uraw.dll }
Note '== identique'
$e = Empreinte "$vf\VolFormat.exe"; Voir 'reinstallation' { Nous } '0 7'; Voir 'VolFormat pas remplace' { "$(Version) $((Empreinte "$vf\VolFormat.exe") -eq $e)" } "$voulue True"
Note '== plus recent'
Set-ItemProperty $cle DisplayVersion '1.10'; Voir 'installation' { Nous } '0 7'; Voir 'version plus recente gardee' { "$(Version) $((Empreinte "$vf\VolFormat.exe") -eq $e)" } '1.10 True'
Set-ItemProperty $cle DisplayVersion $voulue
foreach ($x in @('1.0', '69f4bf2d9d78a44d8373d0176cd59d85a88006e93077f7fef39a2a2bcd84d0ea'), @('1.0.1', 'f04a837def155709ca5b3a8fea1d11fdeef5083f2708d68b9289eea0871e141d')) {
    Note "== $($x[0]) presente"; SansVolFormat; Ancienne $x[0] $x[1]
    if ($x[0] -eq '1.0') {
        Add-Content $hosts "`n127.0.0.1 github.com"; ipconfig /flushdns | Out-Null
        Voir 'sans reseau, 1.0 presente : installation' { Nous } '0 7'; Voir 'sans reseau : 1.0 gardee' { Version } '1.0'
        SansVolFormat; Voir 'sans reseau, VolFormat absent : le driver seul' { Nous } '0 0'; Voir 'driver en service' { (sc.exe query apfshfsd | Out-String) -match 'RUNNING' }
        (Get-Content $hosts) -notmatch 'github' | Set-Content $hosts; ipconfig /flushdns | Out-Null; Ancienne $x[0] $x[1]
    }
    Voir 'installation' { Nous } '0 7'; Voir 'VolFormat mis a jour' { Version } $voulue; Voir 'module commun de chkdsk en place' { Test-Path C:\Windows\System32\uraw.dll }
}
Note '== vrai chkdsk'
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
function Chkdsk($quoi, $code, $texte, [string[]]$o) {
    $r = ('N' | & C:\Windows\System32\chkdsk.exe @o 2>&1) -join ' '; $c = $LASTEXITCODE
    Note "   $($r -replace '\s+', ' ')"; Voir "chkdsk $o, $quoi" { "$c $($r -match $texte)" } "$code True"
}
$l = [ordered]@{ 'P:' = 'APFS'; 'Q:' = 'HFS+ journaled'; 'R:' = 'HFS' }
@('create vdisk file=C:\essai\t.vhdx maximum=320 type=expandable', 'attach vdisk') + ($l.Keys | ForEach-Object { 'create partition primary size=100'; "assign letter=$($_[0])" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
foreach ($d in $l.Keys) { Voir "$d en $($l[$d])" { [Fmt]::Faire("$env:ProgramFiles\ApfsHfs\apfshfs-format.dll", "\??\$d", $l[$d]) } 0; 1..20 | ForEach-Object { [IO.File]::WriteAllBytes("$d\$_.bin", (Octets (9000 * $_) $_)) } }
foreach ($d in $l.Keys) { Chkdsk 'sain' 0 ' 0 (errors|anomalies)' $d; Chkdsk 'sain' 0 ' 0 (errors|anomalies)' $d, '/f' }
foreach ($d in $l.Keys) {
    $x = [IO.File]::Open("$d\ouvert.txt", 'Create'); $x.Write((Octets 5000 9), 0, 5000); $x.Flush(); Chkdsk 'occupe' 3 '(in use|utilise)' $d, '/f'; Chkdsk 'occupe' 0 ' 0 (errors|anomalies)' $d, '/x'; try { $x.Close() } catch { }
    Voir "$d relu" { @(1..20 | Where-Object { (Hache "$d\$_.bin") -ne (Sha (Octets (9000 * $_) $_)) }).Count } 0
}
Disque 't' 'detach vdisk' | Out-Null
tar -xf "$Kit\abime.tgz" -C C:\essai; $deja = [IO.DriveInfo]::GetDrives().Name; Disque 'abime' 'attach vdisk', 'rescan' | Out-Null; Start-Sleep 4
$abimes = @([IO.DriveInfo]::GetDrives().Name | Where-Object { $_ -notin $deja } | ForEach-Object { $_.Substring(0, 2) }); Voir 'deux volumes abimes' { $abimes.Count } 2
foreach ($d in $abimes) { Chkdsk 'abime' 3 '(errors|anomalies)' $d; Chkdsk 'abime' 1 ', 0 remaining|reste 0' $d, '/f'; Chkdsk 'repare' 0 ' 0 (errors|anomalies)' $d }
Disque 'abime' 'detach vdisk' | Out-Null
# Volume NTFS, toujours verifie par Windows : un petit, C: prend plus de cinq minutes.
"create vdisk file=C:\essai\n.vhdx maximum=200 type=expandable", 'attach vdisk', 'create partition primary', 'assign letter=N', 'format fs=ntfs quick' | Set-Content C:\essai\n.txt -Encoding ascii; diskpart /s C:\essai\n.txt | Out-Null; Start-Sleep 1
Chkdsk 'volume NTFS, toujours verifie par Windows' 0 'NTFS' 'N:', '/scan'; Disque 'n' 'detach vdisk' | Out-Null
Note '== desinstallation'
$prog = "$env:ProgramFiles\ApfsHfs"; $p = Start-Process "$prog\Desinstaller.exe" "/S _?=$prog" -PassThru -Wait; Voir 'desinstallation silencieuse' { $p.ExitCode } 0
Voir 'nos formats et nos verificateurs retires' { "$(@(Get-ChildItem $formats -ErrorAction SilentlyContinue).Count) $(@(Get-ChildItem HKLM:\SOFTWARE\VolFormat\Checkers -ErrorAction SilentlyContinue).Count) $(@(Get-Item C:\Windows\System32\uapfs*.dll, C:\Windows\System32\uhfs*.dll -ErrorAction SilentlyContinue).Count)" } '0 0 0'
Voir 'VolFormat reste, avec son module' { "$(Version) $(Test-Path "$vf\VolFormat.exe") $(Test-Path C:\Windows\System32\uraw.dll)" } "$voulue True True"
Note "   service : $((Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd -ErrorAction SilentlyContinue).DeleteFlag) ; au redemarrage : $((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager').PendingFileRenameOperations -match 'apfs|hfs' -join ' ')"
Voir 'reinstallation sans redemarrage : refusee, rien n''est pose' { "$(Nous) $(Test-Path C:\Windows\System32\drivers\apfshfsd.sys)" } '5 0 False'
Voir 'rien ne disparaitra sous son nom au redemarrage' { @((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager').PendingFileRenameOperations -match 'apfshfsd\.sys|uapfs|uhfs|apfshfs-').Count } 0
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

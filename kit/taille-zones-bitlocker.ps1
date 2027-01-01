# BitLocker change-t-il ses trois copies de place ? Un volume a nous, cree sous BitLocker puis rempli jusqu'au dernier fichier, subit ce qui lui fait reecrire
# ces copies : cle ajoutee et retiree, protection suspendue et reprise, verrouillage, debranchement, agrandissement. Apres chacun, leurs places, lues sur le
# disque physique, et tous les fichiers relus. Avant : a quel fichier de NTFS appartiennent ces places et leurs voisines.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\taille-commun.ps1"
trap { Voir "erreur du script : $_ $($_.InvocationInfo.ScriptLineNumber)" { $false }; continue }
if ((Test-Path "$Kit\cas.txt") -and (Get-Content "$Kit\cas.txt") -contains 'SANS TRIM') { Note "   $(fsutil behavior set DisableDeleteNotify 1)" }      # lu par le driver a son chargement
. Poser
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue
. "$Kit\taille-commun-bitlocker.ps1"
$script:attente = 300000
function Places($d) { ([regex]::Matches([T]::Copies($d), '(\d+)(?:=| SANS MARQUE )') | ForEach-Object { $_.Groups[1].Value }) -join ' ' }
function Noter($d, $quoi) { $p = Places $d; if ($p -ne $script:avant) { Note "   PLACES CHANGEES, $quoi : $($script:avant) devient $p" }; $script:avant = $p; $v = (Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -ErrorAction SilentlyContinue).zones; Note "   $quoi : $([T]::Copies($d)) ; driver $(if ($v) { (0..4 | ForEach-Object { [BitConverter]::ToUInt64($v, 8 * $_) }) -join ' ' }) ; marques $([S]::Marques($d))" }
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
/* Toutes les places de la partition, lue sur le disque physique, ou se trouve la marque des copies de BitLocker. */
public static class S {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long a, IntPtr r, uint m);
    public static string Marques(string d) {
        int n; var x = new byte[32]; using (var v = CreateFile(@"\\.\" + d, 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (!DeviceIoControl(v, 0x560000, null, 0, x, 32, out n, IntPtr.Zero)) return "etendue";
        long debut = BitConverter.ToInt64(x, 16), fin = BitConverter.ToInt64(x, 24), a = 0; string r = ""; var b = new byte[1 << 20];
        using (var h = CreateFile(@"\\.\PhysicalDrive" + BitConverter.ToInt32(x, 8), 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            SetFilePointerEx(h, debut, IntPtr.Zero, 0);
            for (; a < fin && ReadFile(h, b, b.Length, out n, IntPtr.Zero) && n > 0; a += n) for (int p = 0; p + 512 <= n; p += 512) if (b[p] == 0x2d && b[p + 1] == 0x46 && b[p + 2] == 0x56 && b[p + 3] == 0x45 && b[p + 4] == 0x2d && b[p + 5] == 0x46) r += (a + p) + "(" + BitConverter.ToInt64(b, p + 16) + ") ";
        }
        return r;
    }
}
'@
Add-Type @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
/* Plages d'un fichier sur le volume, en octets : debut, longueur, ... */
public static class Plages {
    /* Ce que le driver d'essai a vu passer depuis la derniere question. */
    public static string Trace(string d) {
        var o = new byte[65536]; int n;
        using (var h = CreateFile(@"\\.\" + d, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return h.IsInvalid ? "ouverture " + Marshal.GetLastWin32Error() : DeviceIoControl(h, 0x9287C, null, 0, o, o.Length, out n, IntPtr.Zero) ? System.Text.Encoding.ASCII.GetString(o, 0, n) : "erreur " + Marshal.GetLastWin32Error();
    }
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    public static long[] De(string f, long bloc) {
        using (var h = CreateFile(f, 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) {
            if (h.IsInvalid) return new long[] { -1, Marshal.GetLastWin32Error() };
            int n; var o = new byte[65536]; if (!DeviceIoControl(h, 0x90073, new byte[8], 8, o, o.Length, out n, IntPtr.Zero)) return new long[] { -2, Marshal.GetLastWin32Error() };
            int k = BitConverter.ToInt32(o, 0); var r = new long[2 * k]; long v = BitConverter.ToInt64(o, 8);
            for (int i = 0; i < k; i++) { long w = BitConverter.ToInt64(o, 16 + 16 * i); r[2 * i] = BitConverter.ToInt64(o, 24 + 16 * i) * bloc; r[2 * i + 1] = (w - v) * bloc; v = w; }
            return r;
        }
    }
}
'@
# Octets et demandes de chaque disque depuis la derniere question, et les programmes qui ont le plus calcule : quelqu'un occupe-t-il le disque ?
$script:hier = @{}
function Activite {
    $n = @(Get-CimInstance Win32_PerfRawData_PerfDisk_PhysicalDisk | ForEach-Object { $x = @($_.DiskReadBytesPersec, $_.DiskReadsPersec, $_.DiskWriteBytesPersec, $_.DiskWritesPersec | ForEach-Object { [int64]$_ }); $y = $script:hier[$_.Name]; $script:hier[$_.Name] = $x; if ($y -and $_.Name -ne '_Total') { "$($_.Name) : lu $([int](($x[0] - $y[0]) / 1MB)) Mo en $($x[1] - $y[1]), ecrit $([int](($x[2] - $y[2]) / 1MB)) Mo en $($x[3] - $y[3])" } })
    $c = @(Get-Process | ForEach-Object { $k = "p$($_.Id)"; $t = $_.TotalProcessorTime.TotalSeconds; $u = $t - [double]$script:hier[$k]; $script:hier[$k] = $t; [pscustomobject]@{ N = $_.ProcessName; U = $u } } | Sort-Object U -Descending | Select-Object -First 5 | ForEach-Object { "$($_.N) $([Math]::Round($_.U, 1)) s" })
    Note "      disques : $($n -join ' ; ') ; calcul : $($c -join ', ')"
}
function Tracer($d, $max = 40) { Activite; $l = @([Plages]::Trace($d) -split "`n" | Where-Object { $_ }); Note "      trace : $($l.Count) lignes"; $l | Group-Object | Select-Object -First $max | ForEach-Object { Note "        $($_.Count) x $($_.Name)" } }
# A quels fichiers sont les 64 Kio de chaque copie, et ceux d'apres ; et toutes les plages des fichiers reserves.
function Proprietaires($d) {
    $bloc = [int64]((Get-CimInstance Win32_Volume -Filter "DriveLetter='$d'").BlockSize); $z = @((Places $d) -split ' ' | ForEach-Object { [int64]$_ }); $pris = @{}
    $tous = @(Get-ChildItem "$d\" -Recurse -File -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName }) + @("$d\.bitlocker-reserve") | Select-Object -Unique
    foreach ($f in $tous) {
        $p = [Plages]::De($f, $bloc); if ($p.Length -and $p[0] -lt 0) { Note "      $f : erreur $($p[1])"; continue }
        if ($f -match 'bitlocker-reserve|FVE2') { Note "      $f : $($p -join ' ')" }
        for ($i = 0; $i -lt $p.Length; $i += 2) { foreach ($q in $z) { foreach ($k in 0, 1) { $a = $q + 65536 * $k; if ($p[$i] -lt $a + 65536 -and $p[$i] + $p[$i + 1] -gt $a) { $pris["$q+$k"] += "$f ; " } } } }
    }
    foreach ($q in $z) { foreach ($k in 0, 1) { Note "      copie $q, 64 Kio numero $k : $($pris["$q+$k"])" } }
    Voir "$d chaque copie est dans un fichier reserve, et lui seul" { @($z | Where-Object { -not $pris["$_+0"] -or ($pris["$_+0"] -split ' ; ' | Where-Object { $_ -and $_ -notmatch 'bitlocker-reserve|FVE2' }) }).Count } 0
    Voir "$d en ecriture" { "$([IO.DriveInfo]::new($d).DriveFormat) $(Ecrit2 $d)" -match 'oui$' }
}
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices;
/* Image de la memoire du noyau, prise sans arreter Windows. */
public static class Memoire {
    [StructLayout(LayoutKind.Sequential)] struct C { public uint Version, Code; public IntPtr A, B, D, E, Fichier, Arret; public uint Options, Pages; }
    [DllImport("ntdll")] static extern int NtSystemDebugControl(int c, ref C i, int il, IntPtr o, int ol, out int n);
    [DllImport("ntdll")] static extern int RtlAdjustPrivilege(int p, bool oui, bool fil, out bool avant);
    public static string Prendre(string f) {
        bool b; int n, r = RtlAdjustPrivilege(20, true, false, out b); if (r != 0) return "droit " + r.ToString("x");
        using (var s = new FileStream(f, FileMode.Create, FileAccess.ReadWrite, FileShare.None, 4096, FileOptions.WriteThrough | (FileOptions)0x20000000)) {
            var c = new C { Version = 1, Code = 0x161, Fichier = s.SafeFileHandle.DangerousGetHandle() }; r = NtSystemDebugControl(37, ref c, Marshal.SizeOf(c), IntPtr.Zero, 0, out n); return r.ToString("x");
        }
    }
}
'@
# Qui attend quoi dans le noyau : les piles des fils qui passent par BitLocker ou par notre driver.
function Piles {
    if ($script:piles) { return }; $script:piles = $true
    Note "      image memoire : $([Memoire]::Prendre('C:\essai\noyau.dmp')), $([int]((Get-Item C:\essai\noyau.dmp).Length / 1MB)) Mo"
    $kd = "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\kd.exe"
    if (-not (Test-Path $kd)) { try { [Net.ServicePointManager]::SecurityProtocol = 'Tls12'; $w = New-Object Net.WebClient; $w.DownloadFile('https://go.microsoft.com/fwlink/?linkid=2286561', 'C:\essai\sdk.exe'); $s = Start-Process C:\essai\sdk.exe '/features OptionId.WindowsDesktopDebuggers /quiet /norestart' -PassThru; $null = $s.Handle; if (-not $s.WaitForExit(600000)) { Note '      outil trop long' } else { Note "      outil : code $($s.ExitCode)" } } catch { Note "      outil : $_" } }
    if (-not (Test-Path $kd)) { Note '      pas de kd.exe'; return }
    $p = Start-Process $kd '-z C:\essai\noyau.dmp -y srv*C:\sym*https://msdl.microsoft.com/download/symbols -logo C:\essai\kd.txt -c "lm m apfshfsd;!stacks 2 fvevol;!stacks 2 apfshfsd;!locks;q"' -PassThru -WindowStyle Hidden; $null = $p.Handle
    if (-not $p.WaitForExit(900000)) { $p.Kill(); Note '      kd trop long' }
    Get-Content C:\essai\kd.txt -ErrorAction SilentlyContinue | Where-Object { $_.Trim() } | Select-Object -First 900 | ForEach-Object { "KD $_" }
}
# Chaque etape dans un programme a part : une etape bloquee se voit, avec ce qu'attendent ses fils, et l'essai continue.
$env:MOT = [Runtime.InteropServices.Marshal]::PtrToStringAuto([Runtime.InteropServices.Marshal]::SecureStringToBSTR($mot))
function Etape($d, $quoi, $texte) {
    [IO.File]::WriteAllText('C:\essai\etape.ps1', $texte); $s = [Diagnostics.Stopwatch]::StartNew()
    $p = Start-Process powershell '-NoProfile -ExecutionPolicy Bypass -File C:\essai\etape.ps1' -NoNewWindow -PassThru -RedirectStandardOutput C:\essai\etape.txt -RedirectStandardError C:\essai\etape.err; $null = $p.Handle
    if ($p.WaitForExit(180000)) { Note "   $d $quoi : code $($p.ExitCode), $($s.ElapsedMilliseconds) ms $((Get-Content C:\essai\etape.err -ErrorAction SilentlyContinue | Select-Object -First 3) -join ' ')"; Tracer $d; return }
    Voir "$d $quoi finit" { $false }
    foreach ($q in @($p.Id) + @(Get-CimInstance Win32_Service | Where-Object { $_.Name -in 'BDESVC', 'vds', 'defragsvc', 'ShellHWDetection' -and $_.ProcessId } | ForEach-Object { $_.ProcessId })) { $x = Get-Process -Id $q -ErrorAction SilentlyContinue; Note "      $($x.ProcessName) $q : $(@($x.Threads | ForEach-Object { "$($_.Id) $($_.ThreadState) $($_.WaitReason)" }) -join ', ')" }
    Note "      sortie : $((Get-Content C:\essai\etape.txt -ErrorAction SilentlyContinue) -join ' ')"
    $t = Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -ErrorAction SilentlyContinue; foreach ($n in $t.PSObject.Properties | Where-Object { $_.Name -notlike 'PS*' }) { Note "      $($n.Name) = $(@($n.Value) -join ' ')" }
    Piles | Out-Host; Tracer $d 120; $p.WaitForExit(2700000) | Out-Null; Note "   $d $quoi : fini apres $($s.ElapsedMilliseconds) ms"; Tracer $d 120
}
function Verrouiller($d) {
    Etape $d 'verrouiller' "`$ErrorActionPreference = 'Stop'; Lock-BitLocker -MountPoint $d -ForceDismount | Out-Null"
    Etape $d 'deverrouiller' "`$ErrorActionPreference = 'Stop'; Unlock-BitLocker -MountPoint $d -Password (ConvertTo-SecureString `$env:MOT -AsPlainText -Force) | Out-Null"
    Attendre $d; Note "   $d : $([Cle]::Infos("$d\"))"
}
function Agir($d, $relire) {
    foreach ($i in 1..4) { $c = ((Add-BitLockerKeyProtector -MountPoint $d -RecoveryPasswordProtector -WarningAction SilentlyContinue).KeyProtector | Where-Object { $_.RecoveryPassword } | Select-Object -Last 1); Noter $d "cle ajoutee $i"; if ($i -lt 4) { Remove-BitLockerKeyProtector -MountPoint $d -KeyProtectorId $c.KeyProtectorId | Out-Null; Noter $d "cle retiree $i" } else { $secours[$d] = $c.RecoveryPassword } }
    foreach ($i in 1..2) { Suspend-BitLocker -MountPoint $d | Out-Null; Noter $d "suspendu $i"; Resume-BitLocker -MountPoint $d | Out-Null; Noter $d "repris $i" }
    if ($relire) { Verrouiller $d; Noter $d 'verrouille, deverrouille'; Proprietaires $d; Voir "$d apres les changements de cles : contenu" { Contenu $d } '0 faux, 0 en trop'; Voir "$d apres les changements de cles : ecriture" { Ecrit2 $d } 'oui' }
}
# Un fichier existant reecrit sur place : il ne reste plus de place pour en creer un.
function Ecrit2($d) { try { $f = "$d\d\p399"; $o = [IO.File]::ReadAllBytes($f); $s = [IO.File]::Open($f, 'Open', 'ReadWrite'); $s.Write($o, 0, $o.Length); $s.Flush($true); $s.Dispose(); 'oui' } catch { "non, $($_.Exception.Message)" } }
foreach ($c in @(@('P:', 'APFS'), @('Q:', 'HFS+ journaled'), @('S:', 'HFS+'))) {
    $d, $f = $c; if ((Test-Path "$Kit\cas.txt") -and $d -notin (Get-Content "$Kit\cas.txt")) { continue }; Note "== $f, plein, sous BitLocker"; Neuf $d 300 1100 'gpt'; $script:avant = ''
    Format-Volume -DriveLetter $d[0] -FileSystem NTFS -Confirm:$false | Out-Null
    Enable-BitLocker -MountPoint $d -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -ErrorAction Stop -WarningAction SilentlyContinue | Out-Null
    for ($i = 0; $i -lt 120 -and (Get-BitLockerVolume $d).VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
    Noter $d 'NTFS'; foreach ($z in (Places $d) -split ' ') { foreach ($k in -2..4) { $o = [int64]$z + 65536 * $k; if ($o -ge 0) { Note "   octet $o ($k) : $((fsutil volume querycluster $d ([int64][Math]::Floor($o / 4096)) | Out-String) -replace '\s+', ' ')" } } }
    fsutil volume filelayout $d * 2>&1 | Out-String -Stream | Select-String 'FVE2|Extents|Size|VCN' | Where-Object { $_ } | Select-Object -Last 90 | ForEach-Object { Note "   disposition $("$_".Trim())" }
    Agir $d $false
    Voir "$d formate" { [T]::Format($dll, "\??\$d", $f) } 0; Start-Sleep 1; Remplir $d; Marquer $d 1 400
    foreach ($t in 65536, 4096) { $o = Octets $t $t; for ($i = 0; $i -lt 400; $i++) { try { Garder $d "r$t-$i" $o } catch { Remove-Item "$d\r$t-$i" -ErrorAction SilentlyContinue; $h.Remove("$d\r$t-$i"); break } } }
    Note "   plein : $([IO.DriveInfo]::new($d).AvailableFreeSpace) octets libres"; Voir "$d plein" { [IO.DriveInfo]::new($d).AvailableFreeSpace -lt 4MB }; Noter $d 'plein'; Proprietaires $d
    Verrouiller $d; Voir "$d plein : contenu" { Contenu $d } '0 faux, 0 en trop'
    Agir $d $true
    foreach ($mo in 400, 500, 520) {
        foreach ($i in 1..3) { $r = Tailler $d $mo; Tracer $d 80; Noter $d "agrandir a $mo, essai $i : code $r"; if ($r -eq 0) { break } }
        if ($r -ne 0) { Voir "$d agrandi a $mo" { $false }; break }
        Voir "$d agrandi a $mo" { [Math]::Abs((Total $d) - $mo * $M) -lt 2MB }; Start-Sleep 5; Noter $d "$mo, 5 s apres"
        Verrouiller $d; Noter $d "$mo, verrouille, deverrouille"; Voir "$d agrandi a $mo : contenu" { Contenu $d } '0 faux, 0 en trop'; Voir "$d agrandi a $mo : ecriture" { Ecrit2 $d } 'oui'
        Marquer $d $mo 200; Rouvrir $d; Noter $d "$mo, rebranche"; Proprietaires $d; Voir "$d agrandi a $mo, rempli, rebranche : contenu" { Contenu $d } '0 faux, 0 en trop'; Voir "$d agrandi a $mo : verification" { Sain $d } 0
    }
    Agir $d $true; Disque $d[0] 'detach vdisk' | Out-Null
}
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

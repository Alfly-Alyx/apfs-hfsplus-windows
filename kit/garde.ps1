# Lance un essai a part et le surveille : s'il se bloque dans Windows, montre ou il en etait et ce que faisait chaque fil.
param([string]$Kit, [string]$Essai, [int]$Minutes = 13)
Add-Type @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Photo {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("ntdll")] static extern int NtSystemDebugControl(int c, byte[] i, int il, IntPtr o, int ol, out int n);
    [DllImport("ntdll")] static extern int RtlAdjustPrivilege(int p, bool oui, bool fil, out bool avant);
    public static string Prendre(string f) {
        bool b; int n; RtlAdjustPrivilege(20, true, false, out b);
        using (var h = CreateFile(f, 0xC0000000u, 0, IntPtr.Zero, 2, 0xA0000000u, IntPtr.Zero)) {
            if (h.IsInvalid) return "creation, erreur " + Marshal.GetLastWin32Error();
            var c = new byte[64]; c[0] = 1; BitConverter.GetBytes(0x161).CopyTo(c, 4); BitConverter.GetBytes(h.DangerousGetHandle().ToInt64()).CopyTo(c, 40);
            return NtSystemDebugControl(37, c, 64, IntPtr.Zero, 0, out n).ToString("x");
        }
    }
}
'@
$env:RUNNER_TRACKING_ID = ''        # la machine ne doit pas attendre a la fin un programme impossible a arreter
New-Item -ItemType Directory C:\garde -Force | Out-Null
$p = Start-Process powershell "-NoProfile -ExecutionPolicy Bypass -File `"$Kit\$Essai`" -Kit `"$Kit`"" -NoNewWindow -PassThru -RedirectStandardOutput C:\garde\sortie.txt -RedirectStandardError C:\garde\erreurs.txt; $null = $p.Handle
$f = [IO.File]::Open('C:\garde\sortie.txt', 'Open', 'Read', 'ReadWrite'); $l = New-Object IO.StreamReader($f, (New-Object Text.UTF8Encoding($false))); [Console]::OutputEncoding = New-Object Text.UTF8Encoding($false)
$fin = (Get-Date).AddMinutes($Minutes)
do { $fait = $p.WaitForExit(1000); [Console]::Write($l.ReadToEnd()) } while (-not $fait -and (Get-Date) -lt $fin)
Get-Content C:\garde\erreurs.txt | Select-Object -First 20
if ($fait) { exit $p.ExitCode }
"ECHEC bloque apres $Minutes minutes ; photo du noyau : $([Photo]::Prendre('C:\garde\noyau.dmp'))"
$kd = @(Get-Item 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\kd.exe', 'C:\Program Files\Windows Kits\10\Debuggers\x64\kd.exe' -ErrorAction SilentlyContinue)[0]
if (-not $kd) { 'kd.exe absent'; exit 1 }
$q = Start-Process $kd.FullName '-z C:\garde\noyau.dmp -y srv*C:\garde\symboles*https://msdl.microsoft.com/download/symbols -c "lm m apfshfsd;!locks;!stacks 2 apfshfsd;q"' -NoNewWindow -PassThru -RedirectStandardOutput C:\garde\kd.txt
if (-not $q.WaitForExit(400000)) { $q.Kill(); 'kd trop long' }
$t = Get-Content C:\garde\kd.txt; $t | Where-Object { $_ -match '\S' -and $_ -notmatch '^\s+\[ffff|NatVis|dbgerr004|KD: Scanning|Unable to load' } | Select-Object -First 400
# Les fils qui tiennent un verrou, et celui qui attend le cache : pile complete ; pour ce dernier, le fichier concerne (HfspPurge garde Fcb.Section dans rbx, Fcb dans rdi).
$fils = @($t | Select-String 'Threads: (ffff[0-9a-f]{12})' | ForEach-Object { $_.Matches[0].Groups[1].Value }); $q = $t | Select-String 'CcPurgeCacheSection|CcFlushCache' | Select-Object -First 1
$c = @($fils | Select-Object -Unique | ForEach-Object { "!thread $_ 17" })
if ($q) { for ($i = $q.LineNumber; $i -gt 0 -and $t[$i] -notmatch '^\s*[0-9a-f]+\.[0-9a-f]+\s+(ffff[0-9a-f]{12})'; $i--) { }
    $c += ".thread /r $($Matches[1])", 'kn', '.frame /c 5', 'dps @rbx L3', '!ca poi(@rbx)', 'dt nt!_CONTROL_AREA poi(@rbx)', 'dt nt!_SHARED_CACHE_MAP poi(@rbx+8)', '.thread' }
$c += '!stacks 2 Cc', '!stacks 2 nt!Mi', '!exqueue', 'q'
[IO.File]::WriteAllText('C:\garde\c.txt', $c -join "`r`n")
$q = Start-Process $kd.FullName '-z C:\garde\noyau.dmp -y srv*C:\garde\symboles*https://msdl.microsoft.com/download/symbols -cf C:\garde\c.txt' -NoNewWindow -PassThru -RedirectStandardOutput C:\garde\kd2.txt
if (-not $q.WaitForExit(400000)) { $q.Kill(); 'kd trop long' }
'== details'; Get-Content C:\garde\kd2.txt | Where-Object { $_ -match '\S' -and $_ -notmatch '^\s+\[ffff|NatVis|dbgerr004|Unable to load' } | Select-Object -Skip 30 -First 900
exit 1

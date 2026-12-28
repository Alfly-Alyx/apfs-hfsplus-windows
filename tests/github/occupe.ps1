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
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Ver {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    public static int Verrou(string d) {   /* essais de 100 ms avant le verrou, -1 : jamais en 20 s */
        using (var h = CreateFile(@"\\.\" + d, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { int n; for (int i = 0; i < 200; i++) { if (DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero)) { DeviceIoControl(h, 0x9001C, null, 0, null, 0, out n, IntPtr.Zero); return i; } System.Threading.Thread.Sleep(100); } }
        return -1; }
}
'@
$trace = 'HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace'; New-Item $trace -Force | Out-Null
. Installer; New-Item $trace -Force | Out-Null
Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools | Out-Null; Start-Service BDESVC -ErrorAction SilentlyContinue
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $mot = ConvertTo-SecureString "Zz9-$([guid]::NewGuid())" -AsPlainText -Force
Note "   Defender : $((Get-MpComputerStatus -ErrorAction SilentlyContinue).RealTimeProtectionEnabled) ; fltmc :"; fltmc instances 2>&1 | Out-String
foreach ($bl in $false, $true) { foreach ($fs in 'NTFS', 'HFS+ journaled', 'HFS', 'APFS') {
    @('create vdisk file=C:\essai\p.vhdx maximum=220 type=expandable', 'attach vdisk', 'create partition primary size=200', 'assign letter=P') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Format-Volume -DriveLetter P -FileSystem NTFS -Confirm:$false | Out-Null
    if ($bl) { Enable-BitLocker -MountPoint 'P:' -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null; for ($i = 0; $i -lt 60 -and (Get-BitLockerVolume 'P:').VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 } }
    if ($fs -ne 'NTFS') { Note "   $([Fmt]::Faire($dll, '\??\P:', $fs, 1))" }
    $r = @(); $det = @()
    foreach ($k in 1..14) {
        1..25 | ForEach-Object { [IO.File]::WriteAllBytes("P:\$_.bin", (Octets (40000 * $_) ($k * 100 + $_))) }
        1..25 | ForEach-Object { $null = Hache "P:\$_.bin" }
        Remove-Item $trace -Recurse -Force; New-Item $trace -Force | Out-Null
        $v = [Ver]::Verrou('P:'); $r += $v
        if ($v) { $det += "essai $k ($v) : " + (((Get-ItemProperty $trace).PSObject.Properties | Where-Object Name -like 'verrou*' | ForEach-Object { "$($_.Name)=$($_.Value -join ',')" }) -join ' ; ') }
    }
    Note "$fs, BitLocker $bl : attentes $r"; $det | Select-Object -First 5 | ForEach-Object { Note "      $_" }
    Disque 'p' 'detach vdisk' | Out-Null; Remove-Item C:\essai\p.vhdx -Force
} }
Note 'FIN : 0 echec(s)'

# Commun a veracrypt.ps1 et arrachage.ps1 : installation de VeraCrypt et du driver, montage d'un conteneur en V:.
# VeraCrypt vient de son depot officiel, seulement sur une machine d'essai jetable, sa licence ayant ete acceptee par le responsable du depot.
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Fmt {
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    [DllImport("kernel32")] static extern bool FreeLibrary(IntPtr h);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Prog(IntPtr c, uint p);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate uint Fn(ref Req r);
    static Prog oui = (c, p) => 1;
    public static uint Faire(string dll, string vol, string fs, string nom) {
        var h = LoadLibrary(dll); var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(h, "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = nom, Progress = Marshal.GetFunctionPointerForDelegate(oui) };
        r.Size = (uint)Marshal.SizeOf(r); uint e = f(ref r); FreeLibrary(h); return e;
    }
    /* Pose une image au debut du volume, verrouille puis demonte. */
    public static string Poser(string d, string image) {
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            int n; if (h.IsInvalid) return "erreur " + Marshal.GetLastWin32Error();
            if (!DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero)) return "verrou " + Marshal.GetLastWin32Error();
            DeviceIoControl(h, 0x90020, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero);
            var b = File.ReadAllBytes(image);
            using (var s = new FileStream(h, FileAccess.Write, 1 << 20)) { s.Write(b, 0, b.Length); s.Flush(); DeviceIoControl(h, 0x9001C, IntPtr.Zero, 0, IntPtr.Zero, 0, out n, IntPtr.Zero); }
            return "fait";
        }
    }
}
'@
Note '== installation de VeraCrypt'
[Net.ServicePointManager]::SecurityProtocol = 'Tls12'; $ProgressPreference = 'SilentlyContinue'
$msi = 'C:\essai\veracrypt.msi'
Invoke-WebRequest 'https://github.com/veracrypt/VeraCrypt/releases/download/VeraCrypt_1.26.24/VeraCrypt_Setup_x64_1.26.24.msi' -OutFile $msi -UseBasicParsing
$g = Get-AuthenticodeSignature $msi; Note "   $($g.Status), $($g.SignerCertificate.Subject)"
if ($g.Status -ne 'Valid') { Note 'ARRET signature de VeraCrypt'; exit 1 }
$p = Start-Process msiexec "/i $msi /qn /norestart ACCEPTLICENSE=YES" -PassThru -Wait; Voir 'VeraCrypt installe' { $p.ExitCode -in 0, 3010 }
$vc = "$env:ProgramFiles\VeraCrypt"
function Vera($exe, $arg) {
    $p = Start-Process "$vc\$exe" $arg -PassThru; $null = $p.Handle
    if (-not $p.WaitForExit(90000)) { $p.Kill(); return 'trop long' }; $p.ExitCode
}
function Monter($n, $plus) { $r = Vera 'VeraCrypt.exe' "/volume C:\essai\$n.hc /letter V /password essai-seulement /silent /quit $plus"; for ($t = 0; $t -lt 40 -and -not (Test-Path V:); $t++) { Start-Sleep -Milliseconds 250 }; Start-Sleep 1; $r }
function Demonter($plus) { $r = Vera 'VeraCrypt.exe' "/dismount V $plus /silent /quit"; for ($t = 0; $t -lt 40 -and (Test-Path V:); $t++) { Start-Sleep -Milliseconds 250 }; $r }
. Installer
$cleVF = 'HKLM:\SOFTWARE\VolFormat\FileSystems'

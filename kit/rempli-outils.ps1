# Pour rempli.ps1 et vm/ : V: porte un de nos volumes, sur lequel BitLocker est active. Apres commun.ps1.
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
$types = [ordered]@{ 'APFS' = 'APFS'; 'HFS+ journaled' = 'HFS+'; 'HFS' = 'HFS' }
Add-Type @'
using System; using System.IO; using System.Text; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class B {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    static byte[] Lire(string d, long at) {
        var b = new byte[4096]; int n;
        using (var h = CreateFile(d, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { SetFilePointerEx(h, at, IntPtr.Zero, 0); if (!ReadFile(h, b, 4096, out n, IntPtr.Zero)) throw new IOException("lecture " + Marshal.GetLastWin32Error()); }
        return b;
    }
    /* Qui parait ce premier secteur ? */
    public static string Qui(string d, long at) {
        byte[] b; try { b = Lire(d, at); } catch (IOException e) { return e.Message; }
        string m = Encoding.ASCII.GetString(b, 3, 8);
        if (m == "-FVE-FS-") return "BitLocker"; if (Encoding.ASCII.GetString(b, 84, 8) == "AHFSwin1") return "masque";
        if (Encoding.ASCII.GetString(b, 32, 4) == "NXSB") return "APFS"; m = Encoding.ASCII.GetString(b, 1024, 2); return m == "H+" || m == "HX" ? "HFS+" : m == "BD" ? "HFS" : "inconnu " + BitConverter.ToString(b, 0, 16);
    }
    /* Les zones de BitLocker, leur etat et la part deja chiffree. */
    public static string Zones(string d, long at) {
        try {
            var b = Lire(d, at); var r = new StringBuilder();
            for (int i = 0; i < 3; i++) { long z = BitConverter.ToInt64(b, 176 + 8 * i); var m = Lire(d, at + z); r.Append(z + " (" + Encoding.ASCII.GetString(m, 0, 8) + " etat " + BitConverter.ToUInt16(m, 12) + "/" + BitConverter.ToUInt16(m, 14) + " chiffre " + BitConverter.ToInt64(m, 16) + " entete " + BitConverter.ToInt64(m, 56) + ") "); }
            return r.ToString();
        } catch (IOException e) { return e.Message; }
    }
    /* Ce que le driver d'essai a vu passer. */
    public static string Trace(string d) {
        var o = new byte[65536]; int n;
        using (var h = CreateFile(@"\\.\" + d, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(h, 0x9287C, null, 0, o, o.Length, out n, IntPtr.Zero) ? Encoding.ASCII.GetString(o, 0, n) : "trace : erreur " + Marshal.GetLastWin32Error();
    }
}
'@
$secret = "Zz9-$([guid]::NewGuid())"; $env:ESSAI_MOT = $secret; $mot = ConvertTo-SecureString $secret -AsPlainText -Force
# Ce qui remplace la fenetre de Windows
@'
param($Utile)
$s = ConvertTo-SecureString $env:ESSAI_MOT -AsPlainText -Force
$a = @{ MountPoint = 'V:'; EncryptionMethod = 'XtsAes128'; PasswordProtector = $true; Password = $s; WarningAction = 'SilentlyContinue' }; if ($Utile -eq 'oui') { $a.UsedSpaceOnly = $true }
try { $r = Enable-BitLocker @a -ErrorAction Stop; "accepte : $($r.VolumeStatus)" | Set-Content C:\essai\activer.txt } catch { "refuse : $_" | Set-Content C:\essai\activer.txt }
'@ | Set-Content C:\essai\activer.ps1 -Encoding ascii
function Numero { (Get-DiskImage "C:\essai\$script:nom.vhdx").Number }
function Premier { [B]::Qui("\\.\PhysicalDrive$(Numero)", 1MB) }
function Vu { [B]::Qui('\\.\V:', 0) }
function Etat { $v = Get-BitLockerVolume V: -ErrorAction SilentlyContinue; "$($v.VolumeStatus) $($v.LockStatus)" }
# apfshfs-disk rend la main des que BitLocker a commence a proteger le disque : la commande de Windows et le chiffrement continuent apres lui.
function Finir { $vu = 0; foreach ($i in 1..240) { $s = "$((Get-BitLockerVolume V: -ErrorAction SilentlyContinue).VolumeStatus)"; if ($s -like '*InProgress*') { $vu = 0 } elseif ($s -notin '', 'FullyDecrypted') { return $s } elseif (++$vu -ge 45) { return $s }; Start-Sleep 1 }; "pas fini : $s" }
function Abimes { "$(@($script:sommes.Keys | Where-Object { try { (Hache $_) -ne $script:sommes[$_] } catch { $true } }).Count) sur $($script:sommes.Count)" }
function Bons($quoi) { Voir "$quoi, fichiers abimes" { Abimes } "0 sur $($script:sommes.Count)" }
function Sain($quoi) { for ($t = 0; $t -lt 5; $t++) { Lancer "$Kit\apfshfs-disk.exe" 'V: /C' | Out-Null; if ($script:sortie -notmatch 'in use by a program') { break }; Start-Sleep 2 }; if ($script:code) { Note "   $script:sortie" }; Voir "$quoi, volume sain" { $script:code } 0 }
function Garnir($n, $format) {       # V: au format voulu, avec des fichiers dont les empreintes sont gardees
    Voir "$n formate" { [Fmt]::Faire($dll, '\??\V:', $format) } 0
    robocopy C:\Windows\System32\drivers V:\copie /E /MAX:$(if ($Coupes) { 200000 } else { 1500000 }) /R:0 /W:0 /NFL /NDL /NP /NJH /NJS | Out-Null
    $script:sommes = @{}; Get-ChildItem V:\copie -Recurse -File | ForEach-Object { $script:sommes[$_.FullName] = Hache $_.FullName }; Write-VolumeCache V
}
function Faire($n, $format, $mo) {
    $script:nom = $n
    @("create vdisk file=C:\essai\$n.vhdx maximum=$mo type=expandable", 'attach vdisk', 'create partition primary offset=1024', 'assign letter=V') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Garnir $n $format
}
function Activer($utile) { Remove-Item C:\essai\activer.txt -ErrorAction SilentlyContinue; $p = Start-Process "$Kit\apfshfs-disk.exe" "V: /BITLOCKER powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\essai\activer.ps1 $utile" -NoNewWindow -PassThru -RedirectStandardOutput C:\essai\o.txt -RedirectStandardError C:\essai\e.txt; $null = $p.Handle; $p }
function Reponse { "$(Get-Content C:\essai\activer.txt -ErrorAction SilentlyContinue) ; $(Get-Content C:\essai\o.txt, C:\essai\e.txt -ErrorAction SilentlyContinue)" }
function Detacher { Disque $script:nom 'detach vdisk' | Out-Null; for ($i = 0; $i -lt 40 -and (Test-Path V:\); $i++) { Start-Sleep -Milliseconds 250 } }
function Revenir { Start-Sleep 1; Disque $script:nom 'attach vdisk' | Out-Null; Start-Sleep 3; if ((Etat) -like '* Locked') { Unlock-BitLocker V: -Password $mot -ErrorAction SilentlyContinue | Out-Null; Start-Sleep 1 } }
function Tracer($max = 250) { $l = @([B]::Trace('V:') -split "`n" | Where-Object { $_ }); Note "   trace : $($l.Count) lignes"; $l | Group-Object | ForEach-Object { if ($_.Count -gt 1) { "$($_.Name) x$($_.Count)" } else { $_.Name } } | Select-Object -First $max | ForEach-Object { "      $_" } }
function Evts { Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Microsoft-Windows-BitLocker/BitLocker Management'; StartTime = $script:depuis } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -match 'BitLocker|apfshfsd' } | Sort-Object TimeCreated | Group-Object { "$($_.Id) $(($_.Message -replace '\s+', ' '))" } | Select-Object -First 25 | ForEach-Object { "      evt x$($_.Count) $($_.Name.Substring(0, [Math]::Min(170, $_.Name.Length)))" }; $script:depuis = Get-Date }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = "Rempli", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@

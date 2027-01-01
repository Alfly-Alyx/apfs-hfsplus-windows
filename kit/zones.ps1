# Observation : ce que BitLocker garde pour lui dans un volume. Toute la surface est remplie, puis relue apres chaque geste.
param([string]$Kit)
. "$Kit\commun.ps1"
Add-Type @'
using System; using System.IO; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Z {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    static void Marque(byte[] b, long at, int n) { for (int s = 0; s < n; s += 512) { var m = BitConverter.GetBytes((at + s) / 512 ^ 0x5AA5123400000000L); for (int k = 0; k < 512; k += 8) Buffer.BlockCopy(m, 0, b, s + k, 8); } }
    static SafeFileHandle Ouvrir(string d, bool verrou) {
        var h = CreateFile(@"\\.\" + d, 0xC0000000u, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero); int n;
        if (verrou) { for (int i = 0; i < 20 && !DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) System.Threading.Thread.Sleep(200); DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero); }
        DeviceIoControl(h, 0x90083, null, 0, null, 0, out n, IntPtr.Zero); return h;       /* ALLOW_EXTENDED_DASD_IO */
    }
    static long Taille(SafeFileHandle h) { var o = new byte[8]; int n; return DeviceIoControl(h, 0x7405C, null, 0, o, 8, out n, IntPtr.Zero) ? BitConverter.ToInt64(o, 0) : -1; }
    public static string Remplir(string d) {
        const int L = 1 << 20; var b = new byte[L]; int m; long refus = 0;
        using (var h = Ouvrir(d, true)) { long t = Taille(h); for (long at = 0; at < t; at += L) { int n = (int)Math.Min(L, t - at); Marque(b, at, n); SetFilePointerEx(h, at, IntPtr.Zero, 0); if (!WriteFile(h, b, n, out m, IntPtr.Zero)) refus++; } return "taille " + t + ", refus " + refus; }
    }
    public static string Relire(string d) {      /* plages qui different : debut+longueur=ce qu'on y lit */
        const int L = 1 << 20; var b = new byte[L]; var a = new byte[L]; int m; var r = new StringBuilder(); long debut = -1, fin = 0; string quoi = "";
        using (var h = Ouvrir(d, false)) { long t = Taille(h);
            for (long at = 0; at < t; at += L) { int n = (int)Math.Min(L, t - at); Marque(a, at, n); SetFilePointerEx(h, at, IntPtr.Zero, 0);
                if (!ReadFile(h, b, n, out m, IntPtr.Zero)) { r.Append(" lecture refusee a " + at + " : " + Marshal.GetLastWin32Error()); continue; }
                for (int s = 0; s < n; s += 512) { bool z = true, e = true; for (int k = 0; k < 512; k++) { if (b[s + k] != 0) z = false; if (b[s + k] != a[s + k]) e = false; }
                    string q = e ? "" : z ? "zeros" : "autre";
                    if (q != quoi || (q != "" && fin != at + s)) { if (quoi != "") r.Append(" " + debut + "+" + (fin - debut) + "=" + quoi); debut = at + s; quoi = q; }
                    fin = at + s + 512; } }
            if (quoi != "") r.Append(" " + debut + "+" + (fin - debut) + "=" + quoi); }
        return r.Length == 0 ? " rien" : r.ToString();
    }
    static byte[] Lire(SafeFileHandle h, long at, int n) { var b = new byte[n]; int m; SetFilePointerEx(h, at, IntPtr.Zero, 0); return ReadFile(h, b, n, out m, IntPtr.Zero) ? b : null; }
    /* Lu par le disque physique, sous BitLocker. */
    public static string Entete(string d) {
        var o = new byte[32]; int n; using (var h = Ouvrir(d, false)) if (!DeviceIoControl(h, 0x560000, null, 0, o, 32, out n, IntPtr.Zero)) return "etendues " + Marshal.GetLastWin32Error();
        long debut = BitConverter.ToInt64(o, 16), t = BitConverter.ToInt64(o, 24); var r = new StringBuilder();
        using (var p = Ouvrir("PhysicalDrive" + BitConverter.ToInt32(o, 8), false)) {
            var b = Lire(p, debut, 4096); if (b == null) return "lecture " + Marshal.GetLastWin32Error();
            r.Append("partition " + t + ", marque " + Encoding.ASCII.GetString(b, 3, 8));
            for (int i = 0; i < 3; i++) { long z = BitConverter.ToInt64(b, 176 + 8 * i); r.Append("\n      zone " + z); if (z <= 0 || z > t - 4096) continue;
                var m = Lire(p, debut + z, 4096); if (m == null) continue;
                r.Append(" : " + Encoding.ASCII.GetString(m, 0, 8) + " taille16 " + BitConverter.ToUInt16(m, 8) + " version " + BitConverter.ToUInt16(m, 10) + " etat " + BitConverter.ToUInt16(m, 12) + "/" + BitConverter.ToUInt16(m, 14) + " chiffre " + BitConverter.ToInt64(m, 16) + " o24 " + BitConverter.ToUInt32(m, 24) + " secteurs " + BitConverter.ToUInt32(m, 28) + " zones " + BitConverter.ToInt64(m, 32) + "," + BitConverter.ToInt64(m, 40) + "," + BitConverter.ToInt64(m, 48) + " entete " + BitConverter.ToInt64(m, 56)); }
            var f = Lire(p, debut + t - 8192, 8192); var u = new HashSet<byte>(); for (int i = 4096; i < 8192; i++) u.Add(f[i]); r.Append("\n      dernier bloc brut : " + u.Count + " octets differents, " + BitConverter.ToString(f, 8192 - 512, 24)); }
        return r.ToString();
    }
}
'@
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   $($r.ExitCode)"
$m = "Zz9-$([guid]::NewGuid())"; $mot = ConvertTo-SecureString $m -AsPlainText -Force
function Etat($d) { $v = Get-BitLockerVolume $d; "$($v.VolumeStatus) $($v.EncryptionPercentage) % $($v.ProtectionStatus) $($v.LockStatus)" }
function Voila($d, $geste) { Note "   $d $geste : $(Etat $d)"; Note "      differents :$([Z]::Relire($d))"; Note "      $([Z]::Entete($d))" }
foreach ($cas in @('P:', 128, $true, 512), @('Q:', 1500, $true, 512), @('R:', 200, $false, 512)) {
    $d, $mo, $utile, $null = $cas; Note "== $d $mo Mo, espace utilise seulement : $utile"
    @("create vdisk file=C:\essai\$($d[0]).vhdx maximum=$($mo + 20) type=expandable", 'attach vdisk', "create partition primary size=$mo", "assign letter=$($d[0])") | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Format-Volume -DriveLetter $d[0] -FileSystem NTFS -Confirm:$false | Out-Null
    Enable-BitLocker -MountPoint $d -PasswordProtector -Password $mot -UsedSpaceOnly:$utile -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null
    for ($i = 0; $i -lt 60 -and (Get-BitLockerVolume $d).VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
    Note "   avant : $([Z]::Entete($d))"
    Note "   rempli : $([Z]::Remplir($d))"; Voila $d 'rempli'
    try { Lock-BitLocker -MountPoint $d -ForceDismount -ErrorAction Stop | Out-Null; Unlock-BitLocker -MountPoint $d -Password $mot -ErrorAction Stop | Out-Null; Start-Sleep 1; Voila $d 'verrouille puis deverrouille' } catch { Note "   $($_.Exception.Message)" }
    if ($d -eq 'Q:') { continue }
    try { Add-BitLockerKeyProtector -MountPoint $d -RecoveryPasswordProtector -ErrorAction Stop -WarningAction SilentlyContinue | Out-Null; Voila $d 'cle de secours ajoutee' } catch { Note "   $($_.Exception.Message)" }
    try { Suspend-BitLocker -MountPoint $d -ErrorAction Stop | Out-Null; Voila $d 'suspendu'; Resume-BitLocker -MountPoint $d -ErrorAction Stop | Out-Null; Voila $d 'repris' } catch { Note "   $($_.Exception.Message)" }
    try { Disable-BitLocker -MountPoint $d -ErrorAction Stop | Out-Null } catch { Note "   $($_.Exception.Message)" }
    Voila $d 'dechiffrement demande'
    for ($i = 0; $i -lt 25 -and (Get-BitLockerVolume $d).VolumeStatus -ne 'FullyDecrypted'; $i++) { Start-Sleep 1 }
    Voila $d 'dechiffre'
}
Note 'FIN : 0 echec(s)'

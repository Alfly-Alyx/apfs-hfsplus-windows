# Chiffrer avec un mot de passe (APFS) un volume deja rempli qui se trouve sous BitLocker : les zones de BitLocker ne sont ni deplacees ni ecrites.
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
    public static int Lancer(string d, string mot, int volume = 1) {
        var m = Encoding.UTF8.GetBytes(mot); var b = new byte[104 + m.Length]; var g = new byte[96]; System.Security.Cryptography.RandomNumberGenerator.Create().GetBytes(g); int n;
        BitConverter.GetBytes(volume).CopyTo(b, 0); BitConverter.GetBytes(m.Length).CopyTo(b, 4); g.CopyTo(b, 8); m.CopyTo(b, 104);
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(h, 0x9285C, b, b.Length, null, 0, out n, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error();
    }
    public static string Etat(string d) {       /* volume phase faits total erreur */
        var o = new byte[48]; int n; using (var h = CreateFile(d + "\\", 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero))
            return DeviceIoControl(h, 0x92860, null, 0, o, 48, out n, IntPtr.Zero) ? BitConverter.ToInt32(o, 0) + " " + BitConverter.ToInt32(o, 4) + " " + BitConverter.ToInt64(o, 8) + " " + BitConverter.ToInt64(o, 16) + " " + BitConverter.ToInt32(o, 24).ToString("X") : "erreur " + Marshal.GetLastWin32Error();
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
[Cle]::Droit()
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $m = "Zz9-$([guid]::NewGuid())"; $mot = ConvertTo-SecureString $m -AsPlainText -Force; $h = @{}
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   BitLocker : $($r.ExitCode)"
function Faux { "$($h.Count) $(@($h.Keys | Where-Object { try { (Hache $_) -ne $h[$_] } catch { $true } }).Count)" }
function Sain($quoi) { for ($t = 0; $t -lt 5; $t++) { Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; if ($script:sortie -notmatch 'in use by a program') { break }; Start-Sleep 2 }; Voir "$quoi, volume sain" { $script:code } 0 }
function Ouvrir { Unlock-BitLocker P: -Password $mot -ErrorAction SilentlyContinue | Out-Null; Start-Sleep 2; Voir 'deverrouille par BitLocker' { (Get-BitLockerVolume P:).LockStatus } 'Unlocked' }
@('create vdisk file=C:\essai\p.vhdx maximum=320 type=expandable', 'attach vdisk', 'create partition primary size=300', 'assign letter=P') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
Format-Volume -DriveLetter P -FileSystem NTFS -Confirm:$false | Out-Null
Enable-BitLocker P: -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null
for ($i = 0; $i -lt 60 -and (Get-BitLockerVolume P:).VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
Voir 'sous BitLocker' { (Get-BitLockerVolume P:).VolumeStatus } 'FullyEncrypted'
Voir 'formater' { [Fmt]::Faire($dll, '\??\P:', 'APFS', 1) } 0; Voir 'en ecriture' { [Cle]::Infos('P:\') } 'APFS Non'
# Des trous partout : la conversion a de quoi deplacer, et des blocs libres a effacer.
$n = 0; while ((New-Object IO.DriveInfo P).AvailableFreeSpace -gt 60MB) { $n++; $f = "P:\$n.bin"; [IO.File]::WriteAllBytes($f, (Octets (200000 + 7919 * ($n % 90)) $n)); $h[$f] = Hache $f }
1..$n | Where-Object { $_ % 5 -eq 0 } | ForEach-Object { Remove-Item "P:\$_.bin"; $h.Remove("P:\$_.bin") }; Write-VolumeCache P
$garde = 'P:\.bitlocker-reserve'; $avant = [Z]::Entete('P:'); Note "      $avant"; $place = (fsutil file queryextents $garde) -join ' '; Note "   garde : $place"
Voir 'lancer le chiffrement' { [Conv]::Lancer('P:', 'mot de passe') } 0
for ($i = 0; $i -lt 300 -and [Conv]::Etat('P:') -match '^1 '; $i++) { if ($i % 4 -eq 0) { $f = "P:\n$i.bin"; try { [IO.File]::WriteAllBytes($f, (Octets 90000 $i)); $h[$f] = Hache $f } catch { Note "   $f : $($_.Exception.Message)" } }; Start-Sleep 1 }
Note "   fin : $([Conv]::Etat('P:')) apres $i s"; Voir 'termine' { [Conv]::Etat('P:') -match '^0 ' }
Voir 'zones de BitLocker inchangees' { (([Z]::Entete('P:') -split 'dernier bloc')[0]) -eq ($avant -split 'dernier bloc')[0] }; Note "      $([Z]::Entete('P:'))"; Note "   garde : $((fsutil file queryextents $garde) -join ' ')"
Voir 'fichiers' { Faux } "$($h.Count) 0"
Voir 'verrouille par BitLocker' { (Lock-BitLocker P: -ForceDismount).LockStatus } 'Locked'; Ouvrir
Voir 'mot de passe APFS' { [Cle]::Ouvrir('P:\', 'mot de passe') } 'fait'; Voir 'fichiers apres verrouillage' { Faux } "$($h.Count) 0"; Sain 'apres verrouillage'
Disque 'p' 'detach vdisk' | Out-Null; Disque 'p' 'attach vdisk' | Out-Null; Start-Sleep 2; Ouvrir
Voir 'mot de passe APFS' { [Cle]::Ouvrir('P:\', 'mot de passe') } 'fait'; Voir 'toujours en ecriture' { [Cle]::Infos('P:\') } 'APFS Non'; Voir 'fichiers, rebranche' { Faux } "$($h.Count) 0"; Voir 'ecrire' { Creer 'P:\apres.txt' } 'ecrit'; Sain 'rebranche'
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

# Volumes PLEINS sous un vrai BitLocker, verrouilles puis deverrouilles : tout doit se relire. Deux facons de chiffrer, trois formats.
# Si le formatage sous BitLocker est refuse, le volume est rempli ailleurs puis copie bloc par bloc ; il est alors en lecture seule.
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
    public static uint Faire(string dll, string vol, string fs) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = "Non", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
Add-Type @'
using System; using System.IO; using System.Collections.Generic; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Brut {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    /* Octets 3 a 10 du premier secteur de la partition, lus sous BitLocker, par le disque physique. */
    public static string Marque(string d) {
        var o = new byte[32]; var b = new byte[4096]; int n;
        using (var h = CreateFile(@"\\.\" + d, 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (!DeviceIoControl(h, 0x560000, null, 0, o, 32, out n, IntPtr.Zero)) return "etendues " + Marshal.GetLastWin32Error();
        using (var p = CreateFile(@"\\.\PhysicalDrive" + BitConverter.ToInt32(o, 8), 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { SetFilePointerEx(p, BitConverter.ToInt64(o, 16), IntPtr.Zero, 0); return ReadFile(p, b, 4096, out n, IntPtr.Zero) ? System.Text.Encoding.ASCII.GetString(b, 3, 8) : "lecture " + Marshal.GetLastWin32Error(); }
    }
    /* Copie un volume sur un autre de meme taille. Rend "refuses differents (places)". BitLocker rend des zeros dans ses zones reservees, et y perd les ecritures sans erreur. */
    public static string Copier(string de, string vers) {
        const int L = 1 << 20; var b = new byte[L]; var r = new byte[L]; var t = new byte[4096]; int n; long at = 0, refus = 0, faux = 0; string ou = "";
        using (var a = CreateFile(@"\\.\" + de, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) using (var z = CreateFile(@"\\.\" + vers, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (a.IsInvalid || z.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
            for (int i = 0; !DeviceIoControl(a, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 20) return "verrou de la source " + Marshal.GetLastWin32Error(); System.Threading.Thread.Sleep(250); }
            for (int i = 0; !DeviceIoControl(z, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 20) return "verrou " + Marshal.GetLastWin32Error(); System.Threading.Thread.Sleep(250); }
            DeviceIoControl(z, 0x90020, null, 0, null, 0, out n, IntPtr.Zero);
            foreach (var h in new[] { a, z }) DeviceIoControl(h, 0x90083, null, 0, null, 0, out n, IntPtr.Zero);     /* jusqu'au dernier secteur, au-dela de ce que NTFS se compte */
            /* Par morceaux de 1 Mio, puis bloc par bloc dans un morceau refuse ou different : une ecriture qui traverse une zone perd aussi sa fin. */
            for (; ReadFile(a, b, L, out n, IntPtr.Zero) && n > 0; at += n) {
                int m; SetFilePointerEx(z, at, IntPtr.Zero, 0); bool bon = WriteFile(z, b, n, out m, IntPtr.Zero);
                SetFilePointerEx(z, at, IntPtr.Zero, 0); bon = ReadFile(z, r, n, out m, IntPtr.Zero) && bon; for (int i = 0; bon && i < n; i++) bon = b[i] == r[i];
                for (int x = 0; !bon && x < n; x += 4096) {
                    int k = Math.Min(4096, n - x); bool d = false; Array.Copy(b, x, t, 0, k); SetFilePointerEx(z, at + x, IntPtr.Zero, 0); if (!WriteFile(z, t, k, out m, IntPtr.Zero)) refus++;
                    SetFilePointerEx(z, at + x, IntPtr.Zero, 0); if (!ReadFile(z, t, k, out m, IntPtr.Zero)) d = true; for (int i = 0; i < k && !d; i++) d = b[x + i] != t[i]; if (d) { faux++; if (faux < 6) ou += " " + (at + x); }
                }
            }
        }
        return refus + " " + faux + ou;
    }
    /* Empreinte de chaque bloc de 4 Kio, comparee a celle prise avant sous le meme nom : nombre et places des blocs qui different. */
    static Dictionary<string, List<ulong>> photos = new Dictionary<string, List<ulong>>();
    public static string Photo(string d, string nom) {
        const int L = 1 << 20; var b = new byte[L]; var l = new List<ulong>(); int n;
        using (var h = CreateFile(@"\\.\" + d, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
            DeviceIoControl(h, 0x90083, null, 0, null, 0, out n, IntPtr.Zero);
            while (ReadFile(h, b, L, out n, IntPtr.Zero) && n > 0) for (int i = 0; i < n; i += 4096) { ulong x = 14695981039346656037UL; for (int k = i; k < i + 4096 && k < n; k += 8) x = (x ^ BitConverter.ToUInt64(b, k)) * 1099511628211UL; l.Add(x); }
        }
        List<ulong> a; if (!photos.TryGetValue(nom, out a)) { photos[nom] = l; return l.Count + " blocs"; }
        if (a.Count != l.Count) return a.Count + " blocs, puis " + l.Count; int faux = 0; string ou = "";
        for (int i = 0; i < l.Count; i++) if (a[i] != l[i] && ++faux < 9) ou += " " + i; return faux + ou;
    }
}
'@
. Installer
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $mo = 128
function Remplir($d) {      # jusqu'au dernier bloc ; rend les empreintes
    $h = @{}; New-Item -ItemType Directory "$d\d" | Out-Null; $n = 0
    foreach ($taille in 3000000, 70000, 4096) { for (;;) { $n++; $f = "$d\d\$n.bin"; try { [IO.File]::WriteAllBytes($f, (Octets $taille $n)); $h[$f.Substring(2)] = Hache $f } catch { Remove-Item $f -Force -ErrorAction SilentlyContinue; break } } }
    $h
}
function Faux($d, $h) { @($h.Keys | Where-Object { (Hache "$d$_") -ne $h[$_] }).Count }
function Deverrouiller($d) { Unlock-BitLocker -MountPoint $d -Password $mot -ErrorAction Stop | Out-Null; Start-Sleep 2; "$((Get-BitLockerVolume $d).LockStatus)" }
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   $($r.ExitCode)"
$m = "Zz9-$([guid]::NewGuid())"; $mot = ConvertTo-SecureString $m -AsPlainText -Force
foreach ($cas in @('APFS', $true), @('HFS+ journaled', $true), @('HFS', $true), @('APFS', $false), @('HFS+ journaled', $false), @('HFS', $false)) {
    $f, $utile = $cas; $t = "$f, $(if ($utile) { 'espace utilise' } else { 'disque entier' })"; Note "== $t"; $t0 = Get-Date
    @("create vdisk file=C:\essai\p.vhdx maximum=$($mo * 2 + 20) type=expandable", 'attach vdisk', "create partition primary size=$mo", 'assign letter=P', "create partition primary size=$mo", 'assign letter=U') | Set-Content C:\essai\d.txt -Encoding ascii
    diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    Format-Volume -DriveLetter P -FileSystem NTFS -Confirm:$false | Out-Null
    Enable-BitLocker -MountPoint 'P:' -PasswordProtector -Password $mot -UsedSpaceOnly:$utile -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null
    for ($i = 0; $i -lt 90 -and (Get-BitLockerVolume 'P:').VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
    $rc = '{0:X}' -f [Fmt]::Faire($dll, '\??\P:', $f); $ecrit = $rc -eq '0'; Note "   formatage sous BitLocker : $rc"
    if ($ecrit) {
        Voir "$t : volume ouvert en ecriture" { [Cle]::Infos('P:\') -notmatch 'lecture seule' }
        $h = Remplir 'P:'; Voir "$t : vidage" { Write-VolumeCache P } ''
    } else {
        Voir "$t : cree a cote" { [Fmt]::Faire($dll, '\??\U:', $f) } 0
        $h = Remplir 'U:'; Write-VolumeCache U; Note "   copie (refuses, differents, places) : $([Brut]::Copier('U:', 'P:'))"
        Start-Sleep 1; Note "   $([Cle]::Infos('P:\'))"; $h2 = @{}; foreach ($k in $h.Keys) { if ((Hache "P:$k") -eq $h[$k]) { $h2[$k] = $h[$k] } }; Note "   $($h.Count - $h2.Count) fichier(s) perdus des la copie, dans les zones de BitLocker"; $h = $h2
    }
    $place = (Get-PSDrive P).Free; Note "   $($h.Count) fichiers, $place octets libres"
    $nom = "$f$utile"
    if (-not $ecrit) { Note "   $([Brut]::Photo('P:', $nom))" }
    function Relire($geste) {
        Voir "$t, $geste : fichiers perdus" { "$($h.Count -gt 20) $(Faux 'P:' $h)" } 'True 0'
        if (-not $ecrit) { Voir "$t, $geste : blocs changes" { [Brut]::Photo('P:', $nom) } '0' }
        else { Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir "$t, $geste : volume sain" { $script:code } 0 }
    }
    foreach ($tour in 1, 2) {
        Voir "$t : verrouille" { (Lock-BitLocker -MountPoint 'P:' -ForceDismount -ErrorAction Stop).LockStatus } 'Locked'
        Voir "$t : deverrouille" { Deverrouiller 'P:' } 'Unlocked'; Relire "verrou $tour"
    }
    Disque 'p' 'detach vdisk' | Out-Null; Disque 'p' 'attach vdisk' | Out-Null; Start-Sleep 2
    Voir "$t : deverrouille apres debranchement" { Deverrouiller 'P:' } 'Unlocked'; Relire 'debranche'
    Voir "$t : cle de secours, suspension, reprise" { Add-BitLockerKeyProtector -MountPoint 'P:' -RecoveryPasswordProtector -ErrorAction Stop -WarningAction SilentlyContinue | Out-Null; Suspend-BitLocker -MountPoint 'P:' -ErrorAction Stop | Out-Null; Resume-BitLocker -MountPoint 'P:' -ErrorAction Stop | Out-Null } ''
    Voir "$t : verrouille puis deverrouille" { Lock-BitLocker -MountPoint 'P:' -ForceDismount -ErrorAction Stop | Out-Null; Deverrouiller 'P:' } 'Unlocked'; Relire 'apres reprise'
    Note "   dans le volume : $((Get-ChildItem 'P:\' -Force -Recurse -ErrorAction SilentlyContinue | Where-Object { $_.FullName -notlike 'P:\d*' } | ForEach-Object { $_.FullName }) -join ', ')"
    Voir "$t : aucun evenement 55" { Evenements $t0 } 0
    Disque 'p' 'detach vdisk' | Out-Null; Remove-Item C:\essai\p.vhdx -Force
}
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

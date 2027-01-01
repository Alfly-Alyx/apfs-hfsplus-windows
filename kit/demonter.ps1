# Demontage force pendant que des programmes ecrivent, par un fichier ouvert et par une projection en memoire. Une fois le volume remonte, plus aucun
# octet ne doit changer sur le disque a cause de l'ancien montage : ni ecriture, ni page projetee, ni suppression a la fermeture. NTFS
# comme repere, en dernier et a part (-Ntfs) : il peut ne jamais repondre au demontage, et ce programme ne s'arreterait plus.
param([string]$Kit, [switch]$Ntfs)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("Add-Type @'") + 11; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class De {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, ref NativeOverlapped o);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr CreateFileMapping(SafeFileHandle f, IntPtr s, uint p, uint h, uint l, string n);
    [DllImport("kernel32", SetLastError = true)] static extern IntPtr MapViewOfFile(IntPtr m, uint a, uint h, uint l, IntPtr n);
    [DllImport("kernel32", SetLastError = true)] static extern bool FlushViewOfFile(IntPtr a, IntPtr n);
    [DllImport("kernel32")] static extern bool UnmapViewOfFile(IntPtr a);
    [DllImport("kernel32")] static extern bool CloseHandle(IntPtr h);
    const int L = 4 << 20; static SafeFileHandle a, direct, c; static IntPtr carte, vue; static Thread[] fils; static volatile bool fin; static volatile bool demonte;
    public static int Apres, Reussies, Code, CodeVue, Gestes;
    static SafeFileHandle Ouvrir(string n, uint f) { SafeFileHandle h = CreateFile(n, 0xC0010000, 7, IntPtr.Zero, 4, f, IntPtr.Zero); if (h.IsInvalid) throw new Exception("ouvrir " + n + " " + Marshal.GetLastWin32Error()); return h; }
    static void Ecrire(object o) {
        SafeFileHandle h = (SafeFileHandle)o; byte[] b = new byte[65536]; int n; Random r = new Random(h == a ? 1 : 2);
        while (!fin) { r.NextBytes(b); NativeOverlapped v = new NativeOverlapped(); v.OffsetLow = r.Next(L / 65536) * 65536; bool d = demonte; bool bon = WriteFile(h, b, b.Length, out n, ref v); int e = bon ? 0 : Marshal.GetLastWin32Error(); Interlocked.Increment(ref Gestes); if (d) { Apres++; if (bon) Reussies++; else Code = e; Thread.Sleep(5); } }
    }
    /* Sans cet attribut, .NET ne laisse pas attraper une page illisible : le programme s'arrete. */
    [System.Runtime.ExceptionServices.HandleProcessCorruptedStateExceptions, System.Security.SecurityCritical]
    static void Projeter() {
        byte[] b = new byte[4096]; Random r = new Random(3);
        while (!fin) { r.NextBytes(b); bool d = demonte, bon; int e; try { for (int k = 0; k < 64; k++) Marshal.Copy(b, 0, vue + r.Next(L / 4096) * 4096, 4096); bon = FlushViewOfFile(vue, (IntPtr)L); e = bon ? 0 : Marshal.GetLastWin32Error(); } catch (Exception) { bon = false; e = -6; /* page illisible */ } Interlocked.Increment(ref Gestes); if (d) { Apres++; if (bon) Reussies++; else CodeVue = e; Thread.Sleep(5); } }
    }
    public static void Partir(string d) {
        fin = demonte = false; Apres = Reussies = Code = CodeVue = Gestes = 0; byte[] z = new byte[L]; File.WriteAllBytes(d + "\\cache", z); File.WriteAllBytes(d + "\\direct", z); File.WriteAllBytes(d + "\\vue", z); File.WriteAllText(d + "\\efface", "ancien");
        a = Ouvrir(d + "\\cache", 0); direct = Ouvrir(d + "\\direct", 0xA0000000); c = CreateFile(d + "\\efface", 0xC0010000, 7, IntPtr.Zero, 3, 0x04000000, IntPtr.Zero);
        using (SafeFileHandle f = Ouvrir(d + "\\vue", 0)) { carte = CreateFileMapping(f, IntPtr.Zero, 4, 0, 0, null); vue = MapViewOfFile(carte, 2, 0, 0, IntPtr.Zero); if (vue == IntPtr.Zero) throw new Exception("projeter " + Marshal.GetLastWin32Error()); }
        fils = new Thread[] { new Thread(Ecrire), new Thread(Ecrire), new Thread(Projeter) }; fils[0].Start(a); fils[1].Start(direct); fils[2].Start();
    }
    public static int Demonter(string d) {
        using (SafeFileHandle v = CreateFile("\\\\.\\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { int n; if (v.IsInvalid) return -Marshal.GetLastWin32Error(); bool b = DeviceIoControl(v, 0x90020, null, 0, null, 0, out n, IntPtr.Zero); int e = b ? 0 : Marshal.GetLastWin32Error(); demonte = true; return e; }
    }
    public static void Demonte() { demonte = true; }
    public static void Lacher() { fin = true; foreach (Thread t in fils) t.Join(); UnmapViewOfFile(vue); CloseHandle(carte); a.Dispose(); direct.Dispose(); c.Dispose(); }
    /* Empreinte de toute la partition, lue sur le disque physique. */
    public static string Disque(int disque, long de, long taille) {
        byte[] b = new byte[1 << 20]; ulong x = 14695981039346656037UL; int n; using (SafeFileHandle h = CreateFile("\\\\.\\PhysicalDrive" + disque, 0x80000000, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) {
            if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); SetFilePointerEx(h, de, IntPtr.Zero, 0);
            for (; taille > 0; taille -= n) { if (!ReadFile(h, b, (int)Math.Min(taille, b.Length), out n, IntPtr.Zero) || n == 0) return "lecture " + Marshal.GetLastWin32Error(); for (int i = 0; i < n; i += 8) x = (x ^ BitConverter.ToUInt64(b, i)) * 1099511628211UL; }
        }
        return x.ToString("X16");
    }
}
'@
if (-not $Ntfs) { . Poser }
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $t0 = Get-Date
if (-not $Ntfs) {
@('create vdisk file=C:\essai\f.vhdx maximum=420 type=expandable', 'attach vdisk') + ('N', 'P', 'Q', 'S' | ForEach-Object { 'create partition primary size=100'; "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2; Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
}
# FSCTL_INVALIDATE_VOLUMES, trois derniers tours : reserve au systeme, envoye au driver et non au volume.
@'
param($d, $n)
Add-Type @"
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Iv {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, ref IntPtr i, int il, IntPtr o, int ol, out int n, IntPtr v);
    public static int Faire(string d, string n) { using (var v = CreateFile("\\\\.\\" + d, 0, 7, IntPtr.Zero, 3, 0, IntPtr.Zero)) using (var f = CreateFile("\\\\?\\GLOBALROOT\\" + n, 0x80000000, 7, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
        if (v.IsInvalid || f.IsInvalid) return -Marshal.GetLastWin32Error(); var h = v.DangerousGetHandle(); int k; return DeviceIoControl(f, 0x90054, ref h, 8, IntPtr.Zero, 0, out k, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error(); } }
}
"@
[Iv]::Faire($d, $n) | Set-Content C:\essai\iv.txt
'@ | Set-Content C:\essai\iv.ps1 -Encoding utf8
function Invalider($d, $n) {
    Remove-Item C:\essai\iv.txt -ErrorAction SilentlyContinue; schtasks /create /f /tn iv /sc once /st 00:00 /ru SYSTEM /rl highest /tr "powershell -ExecutionPolicy Bypass -File C:\essai\iv.ps1 $d $n" | Out-Null; schtasks /run /tn iv | Out-Null
    for ($i = 0; $i -lt 240 -and -not (Test-Path C:\essai\iv.txt); $i++) { Start-Sleep -Milliseconds 250 }; Start-Sleep 1; [De]::Demonte(); "$(Get-Content C:\essai\iv.txt)" -as [int]
}
$formats = @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS'); if ($Ntfs) { $formats = , @('N', 'NTFS') }
foreach ($c in $formats) {
    $l, $f = $c; $d = "${l}:"; $repere = $f -eq 'NTFS'; Note "== $f"; if (-not $repere) { Voir "$f formate" { [Fu]::Formater($dll, "\??\$d", $f) } 0 }
    $p = Get-Partition -DriveLetter $l; $change = 0; $reussies = 0; $perdus = 0; $codes = @{}; $gestes = 0
    for ($tour = 0; $tour -lt 12; $tour++) {
        [De]::Partir($d); Start-Sleep -Milliseconds (200 + 37 * $tour); if ($repere) { Note "   tour $tour : demontage demande" }; $e = if ($tour -ge 9) { Invalider $d $(if ($repere) { 'Ntfs' } else { 'FileSystem\ApfsHfs' }) } else { [De]::Demonter($d) }; $gestes += [De]::Gestes
        if ($e) { if ($repere) { Note "   tour $tour : demontage refuse, erreur $e" } else { Voir "$f, tour $tour : demontage" { $e } 0 } }
        $vu = Test-Path "$d\cache"                                              # remonte
        Remove-Item "$d\efface" -Force -ErrorAction SilentlyContinue; [IO.File]::WriteAllText("$d\efface", "neuf $tour"); [IO.File]::WriteAllBytes("$d\neuf", (Octets 3000000 $tour)); $h = Hache "$d\neuf"
        Write-VolumeCache $l; Start-Sleep 3; $un = [De]::Disque($p.DiskNumber, $p.Offset, $p.Size)
        Start-Sleep -Milliseconds 500; $deux = [De]::Disque($p.DiskNumber, $p.Offset, $p.Size)
        [De]::Lacher(); [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Start-Sleep 3; $trois = [De]::Disque($p.DiskNumber, $p.Offset, $p.Size)
        if ($un -ne $deux -or $deux -ne $trois) { $change++; Note "   tour $tour : $un, $deux, $trois" }
        $reussies += [De]::Reussies; $codes["$([De]::Code) $([De]::CodeVue)"]++
        $n = try { [IO.File]::ReadAllText("$d\efface") } catch { "$_" }
        if (-not $vu -or $n -ne "neuf $tour" -or (Hache "$d\neuf") -ne $h) { $perdus++; Note "   tour $tour : remonte $vu, efface '$n'" }
    }
    $dit = "$gestes gestes avant les demontages ; erreurs rendues ensuite (ecriture, projection) : $(($codes.Keys | ForEach-Object { "$_ : $($codes[$_]) fois" }) -join ', ')"; Note "   $dit"
    if ($repere) { Note "   repere NTFS : $change disque(s) change(s), $reussies ecriture(s) acceptee(s) apres le demontage, $perdus perdu(s)"; continue }
    Voir "$f : des ecritures etaient en cours" { $gestes -gt 100 }
    Voir "$f : aucun octet du disque change par l'ancien montage" { $change } 0
    Voir "$f : aucune ecriture acceptee par l'ancien montage" { $reussies } 0
    Voir "$f : fichiers du nouveau montage intacts, suppression a la fermeture comprise" { $perdus } 0
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f : volume sain" { $script:code } 0
    # Formate pendant que l'ancien montage a encore des fichiers ouverts.
    [De]::Partir($d); Start-Sleep -Milliseconds 300; $null = [De]::Demonter($d); $r = [Fu]::Formater($dll, "\??\$d", $f); Note "   formatage avec l'ancien montage encore ouvert : $r"
    if (-not $r) { $un = [De]::Disque($p.DiskNumber, $p.Offset, $p.Size) }; Start-Sleep 1; [De]::Lacher(); Start-Sleep 2
    if (-not $r) { Voir "$f : volume neuf intact" { [De]::Disque($p.DiskNumber, $p.Offset, $p.Size) } $un; Voir "$f : volume neuf vide" { Test-Path "$d\cache" } $false; Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f : volume neuf sain" { $script:code } 0 }
}
if ($Ntfs) { Note 'FIN du repere'; exit 0 }
# Demontage force, puis disque retire alors que l'ancien montage garde des fichiers ouverts et projetes ; relaches ensuite seulement.
foreach ($c in @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS')) {
    $l, $f = $c; $d = "${l}:"; $n = 0
    foreach ($tour in 1..4) {
        [De]::Partir($d); Start-Sleep -Milliseconds (150 * $tour); if ($tour % 2) { $null = [De]::Demonter($d) }; if ($tour -ge 3) { $null = Test-Path "$d\cache" }
        Disque 'f' 'detach vdisk' | Out-Null; [De]::Demonte(); Start-Sleep 1; [De]::Lacher(); [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Start-Sleep 1
        Disque 'f' 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 60 -and -not (Test-Path "$d\cache"); $i++) { Start-Sleep -Milliseconds 500 }; if (Test-Path "$d\cache") { $n++ }
    }
    Voir "$f : quatre retraits avec des fichiers ouverts et projetes, le volume revient" { $n } 4
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f : volume sain ensuite" { $script:code } 0
}
Voir 'aucun evenement 55' { Evenements $t0 } 0
$ligne = "powershell -NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Kit `"$((Resolve-Path $Kit).Path)`" -Ntfs > C:\essai\ntfs.txt 2>&1"; Set-Content C:\essai\ntfs.cmd $ligne -Encoding ascii
schtasks /create /f /tn ntfs /sc once /st 00:00 /ru SYSTEM /rl highest /tr C:\essai\ntfs.cmd | Out-Null; schtasks /run /tn ntfs | Out-Null
for ($i = 0; $i -lt 400 -and -not ((Get-Content C:\essai\ntfs.txt -ErrorAction SilentlyContinue) -match 'FIN du repere'); $i++) { Start-Sleep 1 }
Note "repere NTFS, a part, $(if ($i -ge 400) { 'sans reponse apres 400 s' } else { "fini en $i s" }) :"; Get-Content C:\essai\ntfs.txt | ForEach-Object { "    $_" }
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

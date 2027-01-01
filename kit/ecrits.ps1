# Demontage force pendant des ecritures, en local et par un partage reseau de la meme machine : toute ecriture dont le programme a recu "reussi"
# doit se retrouver dans le fichier une fois le volume remonte, y compris celles commencees avant le demontage et finies pendant.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("Add-Type @'") + 11; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
/* Un fichier, un fil. Chaque bloc ne contient que le numero de l'ecriture. */
public class Ec {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, IntPtr b, int l, out int n, ref NativeOverlapped o);
    [DllImport("kernel32")] static extern IntPtr VirtualAlloc(IntPtr a, IntPtr s, uint t, uint p);
    [DllImport("kernel32")] static extern bool VirtualFree(IntPtr a, IntPtr s, uint t);
    public static volatile bool Fin; public static string Dit;
    string local; int bloc, blocs; SafeFileHandle h; Thread fil; int[] acceptee, demandee; public int Reussies, Code;
    public Ec(string chemin, string vrai, int taille, int nombre, uint drapeaux) {
        local = vrai; bloc = taille; blocs = nombre; acceptee = new int[nombre]; demandee = new int[nombre];
        h = CreateFile(chemin, 0xC0000000, 7, IntPtr.Zero, 2, drapeaux, IntPtr.Zero); if (h.IsInvalid) throw new Exception("ouvrir " + chemin + " " + Marshal.GetLastWin32Error());
        fil = new Thread(Faire); fil.Start();
    }
    void Faire() {
        IntPtr p = VirtualAlloc(IntPtr.Zero, (IntPtr)bloc, 0x3000, 4); int[] b = new int[bloc / 4]; Random r = new Random(bloc + blocs); int n, v = 0, echecs = 0;
        while (!Fin && echecs < 3) {
            v++; int i = v <= blocs ? v - 1 : r.Next(blocs); for (int k = 0; k < b.Length; k++) b[k] = v; Marshal.Copy(b, 0, p, b.Length);
            NativeOverlapped o = new NativeOverlapped(); o.OffsetLow = i * bloc; demandee[i] = v;
            if (WriteFile(h, p, bloc, out n, ref o) && n == bloc) { acceptee[i] = v; Reussies++; } else { Code = Marshal.GetLastWin32Error(); echecs++; }
        }
        VirtualFree(p, IntPtr.Zero, 0x8000);
    }
    public void Lacher() { fil.Join(); h.Dispose(); }
    /* Nombre de blocs dont une ecriture acceptee manque. Une ecriture refusee ensuite peut avoir laisse une partie de son contenu. */
    public int Perdus() {
        int perdus = 0; byte[] t; using (FileStream f = new FileStream(local, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete)) { t = new byte[Math.Max((int)f.Length, bloc * blocs)]; int lu = 0, n; while ((n = f.Read(t, lu, t.Length - lu)) > 0) lu += n; }
        for (int i = 0; i < blocs; i++) for (int k = 0; k < bloc; k += 4) { int v = BitConverter.ToInt32(t, i * bloc + k); if (v != acceptee[i] && v != demandee[i]) { perdus++; Dit = Path.GetFileName(local) + " bloc " + i + "+" + k + " : " + v + ", accepte " + acceptee[i] + ", demande " + demandee[i]; break; } }
        return perdus;
    }
    public static int Demonter(string d) {
        using (SafeFileHandle v = CreateFile("\\\\.\\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { int n; if (v.IsInvalid) return -Marshal.GetLastWin32Error(); return DeviceIoControl(v, 0x90020, null, 0, null, 0, out n, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error(); }
    }
}
'@
. Poser
New-Item HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -Force | Out-Null
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; Start-Service LanmanServer, LanmanWorkstation -ErrorAction SilentlyContinue
@('create vdisk file=C:\essai\f.vhdx maximum=620 type=expandable', 'attach vdisk') + ('P', 'Q', 'S' | ForEach-Object { 'create partition primary size=200'; "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
foreach ($c in @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS')) {
    $l, $f = $c; $d = "${l}:"; Note "== $f"; Voir "$f formate" { [Fu]::Formater($dll, "\??\$d", $f) } 0
    $null = New-SmbShare -Name "ecrits$l" -Path "$d\" -FullAccess $(if ($env:USERNAME -like '*$') { 'NT AUTHORITY\SYSTEM' } else { "$env:COMPUTERNAME\$env:USERNAME" }) -ErrorAction SilentlyContinue; $p = "\\localhost\ecrits$l"
    Voir "$f : partage ouvert" { Test-Path "$p\" }
    $somme = @{}; $perdus = @{}; $codes = @{}; $refus = 0
    for ($tour = 0; $tour -lt 25; $tour++) {
        [Ec]::Fin = $false; $tous = [ordered]@{}
        $tous['local'] = New-Object Ec "$d\local", "$d\local", 65536, 64, 0; $tous['local, petits'] = New-Object Ec "$d\petits", "$d\petits", 4096, 400, 0
        foreach ($k in @('partage, 64 Ko', 'p64', 65536, 64), @('partage, 1 Mo', 'p1m', 1048576, 8), @('partage, 512 Ko', 'p512', 524288, 12), @('partage, 256 Ko immediates', 'p256', 262144, 16, 0xA0000000l)) { $tous[$k[0]] = New-Object Ec "$p\$($k[1])", "$d\$($k[1])", $k[2], $k[3], ([uint32]$(if ($k[4]) { $k[4] } else { 0x20000000 })) }
        Start-Sleep -Milliseconds (250 + 31 * $tour); $e = [Ec]::Demonter($d); if ($e) { $refus++; Note "   tour $tour : demontage, erreur $e" }
        Start-Sleep -Milliseconds 300; [Ec]::Fin = $true; foreach ($x in $tous.Values) { $x.Lacher() }
        for ($i = 0; $i -lt 40 -and -not (Test-Path "$d\local"); $i++) { Start-Sleep -Milliseconds 250 }
        foreach ($k in $tous.Keys) { $somme[$k] += $tous[$k].Reussies; $codes["$k : $($tous[$k].Code)"]++; $n = try { $tous[$k].Perdus() } catch { Note "   tour $tour, $k : $_"; 1 }; if ($n) { Note "   tour $tour, $k : $n bloc(s) perdu(s), $([Ec]::Dit)" }; $perdus[$k] += $n }
    }
    Voir "$f : demontages faits" { $refus } 0
    foreach ($k in $somme.Keys | Sort-Object) { Voir "$f, $k : $($somme[$k]) ecritures acceptees, aucune perdue" { "$($somme[$k] -gt 50) $($perdus[$k])" } 'True 0' }
    Note "   erreurs rendues : $(($codes.Keys | Sort-Object | ForEach-Object { "$_ ($($codes[$_]) fois)" }) -join ' ; ')"
    Remove-SmbShare "ecrits$l" -Force -ErrorAction SilentlyContinue
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f : volume sain" { $script:code } 0
}
$t = Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -ErrorAction SilentlyContinue
Note "ecritures en deux temps (IRP_MN_MDL) vues par le driver : finies $($t.'deux temps'), refusees $($t.'deux temps, refus')"
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

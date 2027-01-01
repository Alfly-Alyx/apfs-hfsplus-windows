# Memoire refusee au driver, expres (kit ESSAI, valeur Faim du service). Un vidage demande par un programme ne doit jamais reussir si la validation n'a
# pas eu lieu ; rien de ce qui a ete accepte ne doit se perdre ; le volume doit reprendre des que la memoire revient, sans remontage.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\ras-bord.ps1"); $a = $source.IndexOf("Add-Type @'") + 11; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.Threading; using System.Collections.Generic; using Microsoft.Win32;
public static class Faim {
    static List<FileStream> ouverts = new List<FileStream>(); static Dictionary<string, int> la = new Dictionary<string, int>(); static int graine = 1;
    const string Cle = "HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Services\\apfshfsd";
    public static void Regler(int p) { Registry.SetValue(Cle, "Faim", p, RegistryValueKind.DWord); Thread.Sleep(400); }
    public static void Plus_tard(int ms) { var t = new Thread(delegate() { Thread.Sleep(ms); Regler(0); }); t.IsBackground = true; t.Start(); }
    public static int Compte(string n) { object o = Registry.GetValue(Cle + "\\Trace", n, 0); return o == null ? 0 : (int)o; }
    static byte[] Suite(int g) { byte[] b = new byte[2000 + g * 37 % 60000]; new Random(g).NextBytes(b); return b; }
    static int Code(Exception e) { return e.HResult & 0xffff; }
    static bool Memoire(int c) { return c == 1450 || c == 8 || c == 14 || c == 1453 || c == 1455; }
    public static void Debut() { la.Clear(); ouverts.Clear(); }
    /* Ecrits sans vidage, et gardes ouverts. */
    public static string Ecrire(string r, int n) { Directory.CreateDirectory(r); for (int i = 0; i < n; i++) { int g = graine++; string f = r + "\\o" + g; var s = new FileStream(f, FileMode.Create, FileAccess.ReadWrite, FileShare.ReadWrite, 1); byte[] b = Suite(g); s.Write(b, 0, b.Length); ouverts.Add(s); la[f] = g; } return n + " ecrits"; }
    /* Combien de vidages ont reussi, combien refuses faute de memoire. */
    public static string Vider() { int ok = 0, non = 0; string autre = ""; foreach (var s in ouverts) try { s.Flush(true); ok++; } catch (IOException e) { if (Memoire(Code(e))) non++; else autre += " " + Code(e); } return ok + " reussis, " + non + " refuses" + autre; }
    public static void Fermer() { foreach (var s in ouverts) s.Dispose(); ouverts.Clear(); }
    /* Chaque fichier entierement accepte, vidage compris, est du. */
    public static string Insister(string r, int n) {
        try { Directory.CreateDirectory(r); } catch (Exception) { }
        int ok = 0, non = 0; string autre = ""; for (int i = 0; i < n; i++) { int g = graine++; string f = r + "\\i" + g; byte[] b = Suite(g);
            try { using (var s = new FileStream(f, FileMode.Create, FileAccess.Write, FileShare.None, 1)) { s.Write(b, 0, b.Length); s.Flush(true); } la[f] = g; ok++; }
            catch (Exception e) { int c = Code(e); if (Memoire(c)) non++; else autre += " " + e.GetType().Name + " " + c; } }
        return ok + " acceptes, " + non + " refuses" + (autre.Length > 200 ? autre.Substring(0, 200) : autre); }
    public static string Relire() { int faux = 0; string ou = ""; foreach (var k in la) { string x = null; try { byte[] b, s = Suite(k.Value); using (var l = new FileStream(k.Key, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete)) { b = new byte[l.Length]; int o = 0, n; while (o < b.Length && (n = l.Read(b, o, b.Length - o)) > 0) o += n; } if (b.Length != s.Length) x = "taille " + b.Length; else for (int i = 0; i < b.Length; i++) if (b[i] != s[i]) { x = "octet " + i; break; } } catch (Exception e) { x = "erreur " + Code(e); } if (x != null && ++faux < 6) ou += " | " + k.Key + " " + x; } return faux + ou; }
}
'@
. Poser
New-Item HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -Force | Out-Null
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $lettres = 'P', 'Q', 'R', 'S'
@('create vdisk file=C:\essai\f.vhdx maximum=1000 type=expandable', 'attach vdisk') + @('P', 'Q', 'R' | ForEach-Object { 'create partition primary size=240', "assign letter=$_" }) + @('create partition primary', 'assign letter=S') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
$tous = @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('R', 'HFS+'), @('S', 'HFS')
foreach ($c in $tous) { Voir "$($c[1]) formate" { [Ras]::Formater($dll, "\??\$($c[0]):", $c[1]) } 0 }
function Rebrancher { Disque 'f' 'detach vdisk' | Out-Null; Start-Sleep 1; Disque 'f' 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 60 -and @($lettres | Where-Object { -not (Test-Path "${_}:\") }).Count; $i++) { Start-Sleep -Milliseconds 500 }; Start-Sleep 1 }
$t0 = Get-Date
foreach ($c in $tous) {
    $l, $f = $c; $d = "${l}:"; Note "== $f sur $d"; [Faim]::Debut(); $avant = [Faim]::Compte('secours')
    Note "   $([Faim]::Ecrire("$d\t", 60))"
    [Faim]::Regler(100); $v = [Faim]::Vider(); [Faim]::Regler(0); Note "   memoire refusee a chaque demande : $v"
    Voir "$f : aucun vidage annonce reussi sans memoire" { $v } '0 reussis, 60 refuses'
    Voir "$f : tout se vide des que la memoire revient, sans remontage" { [Faim]::Vider() } '60 reussis, 0 refuses'
    foreach ($p in 3, 20, 50) {
        [Faim]::Regler($p); $v = [Faim]::Insister("$d\t", 80); Start-Sleep 3; [Faim]::Regler(0); Note "   $p % de refus : $v"
        Voir "$f : a $p %, seules erreurs, manque de memoire" { $v -match 'refuses$' }
    }
    Voir "$f : ecrire de nouveau, sans remontage" { [Faim]::Insister("$d\t", 20) } '20 acceptes, 0 refuses'
    Voir "$f : contenus" { [Faim]::Relire() } '0'
    Note "   $([Faim]::Ecrire("$d\t", 60)) juste avant le demontage"; [Faim]::Fermer()
    [Faim]::Regler(100); [Faim]::Plus_tard(4000); fsutil volume dismount $d | Out-Null; Start-Sleep 5; [Faim]::Regler(0)
    Voir "$f : contenus apres un demontage commence sans memoire" { [Faim]::Relire() } '0'
    Rebrancher; Voir "$f : contenus apres un debranchement" { [Faim]::Relire() } '0'
    [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f : volume sain" { $script:code } 0
    Voir "$f : la reserve du driver a servi" { [Faim]::Compte('secours') -gt $avant }
    Note "   refus au total : $([Faim]::Compte('refus')), demandes passees par la reserve : $([Faim]::Compte('secours'))"
}
Voir 'aucun evenement 55' { Evenements $t0 } 0
Voir 'aucune ecriture perdue annoncee par Windows' { @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 50, 57, 140, 137; StartTime = $t0 } -ErrorAction SilentlyContinue | ForEach-Object { Note "   $($_.Id) $($_.Message -replace '\s+', ' ')"; $_ }).Count } 0
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

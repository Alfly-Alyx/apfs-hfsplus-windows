# Raccourcir un fichier a une taille quelconque puis le rallonger : ce qui suit l'ancienne fin doit etre fait de zeros, pas de l'ancien contenu, en
# memoire comme sur le disque. Beaucoup de fichiers, plusieurs fils, ecritures ordinaires et par projection. NTFS comme repere.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("`nAdd-Type @'") + 12; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.IO.MemoryMappedFiles; using System.Threading; using System.Collections.Generic;
/* Chaque fil a ses fichiers et leur contenu attendu en memoire. */
public class Tr {
    const int N = 120, Max = 200000; byte[][] la = new byte[N][]; string r; Random x; int ops; Thread fil; public int Faux, Gestes, Fautes, Projetes, Bloques; public string Dit = "";
    FileStream[] ouverts = new FileStream[N];
    public Tr(string dossier, int graine, int combien) { r = dossier; Directory.CreateDirectory(r); x = new Random(graine); ops = combien; for (int i = 0; i < N; i++) la[i] = new byte[0]; }
    FileStream Ouvrir(int i) { if (ouverts[i] == null) ouverts[i] = new FileStream(r + "\\" + i, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.ReadWrite, 1); return ouverts[i]; }
    void Comparer(int i, string quand) {
        byte[] b = new byte[la[i].Length]; int lu = 0, n; FileStream s = Ouvrir(i); long taille = s.Length; s.Position = 0; while (lu < b.Length && (n = s.Read(b, lu, b.Length - lu)) > 0) lu += n;
        int k = 0; while (k < b.Length && b[k] == la[i][k]) k++;
        if (taille != la[i].Length || k < b.Length) { Faux++; int f = k; while (f < b.Length && b[f] != la[i][f]) f++; if (Dit.Length < 900) Dit += quand + " " + i + " : taille " + taille + "/" + la[i].Length + ", faux de " + k + " a " + f + (k < b.Length ? ", attendu " + la[i][k] + " lu " + b[k] : "") + " ; "; la[i] = new byte[0]; s.SetLength(0); }
    }
    void Faire() {
        for (int o = 0; o < ops; o++) try {
            int i = x.Next(N), q = x.Next(100); FileStream s = Ouvrir(i); byte[] a = la[i]; Gestes++;
            if (q < 35) { int de = x.Next(4) == 0 ? x.Next(Max) : x.Next(a.Length + 1), n = 1 + x.Next(x.Next(3) == 0 ? 60000 : 5000); byte[] b = new byte[n]; x.NextBytes(b); for (int k = 0; k < n; k++) if (b[k] == 0) b[k] = 1; byte[] z = new byte[Math.Max(a.Length, de + n)]; a.CopyTo(z, 0); b.CopyTo(z, de); s.Position = de; s.Write(b, 0, n); la[i] = z; }
            else if (q < 70) { int t = a.Length == 0 ? 0 : x.Next(a.Length), g = t + x.Next(x.Next(2) == 0 ? 5000 : 50000); byte[] z = new byte[g]; Array.Copy(a, z, t); s.SetLength(t); if (x.Next(4) == 0) Thread.Sleep(x.Next(3)); s.SetLength(g); la[i] = z; if (x.Next(2) == 0) Comparer(i, "rallonge"); }
            else if (q < 78) {                  /* projection, une fois sur deux plus longue que le fichier : Windows le rallonge pendant qu'il la cree ; avec ou sans cache deja ouvert */
                int g = x.Next(2) == 0 || a.Length == 0 ? a.Length + 1 + x.Next(20000) : a.Length, de = x.Next(g), n = Math.Min(g - de, 1 + x.Next(9000)); byte[] b = new byte[n], z = new byte[g]; x.NextBytes(b); a.CopyTo(z, 0); b.CopyTo(z, de); s.Dispose(); ouverts[i] = null;
                using (var l = new FileStream(r + "\\" + i, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1)) { if (x.Next(2) == 0) l.Read(new byte[5000], 0, 5000); using (var e = new FileStream(r + "\\" + i, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite, 1)) using (var m = MemoryMappedFile.CreateFromFile(e, null, g, MemoryMappedFileAccess.ReadWrite, null, HandleInheritability.None, true)) using (var v = m.CreateViewAccessor()) v.WriteArray(de, b, 0, n); } la[i] = z; Projetes++; }
            else if (q < 86) { ouverts[i].Dispose(); ouverts[i] = null; }
            else if (q < 90) s.Flush(true);
            else Comparer(i, "relu");
        } catch (Exception e) { if (Fautes++ < 3) Dit += e.GetType().Name + " " + e.Message + " ; "; }
        for (int i = 0; i < N; i++) { if (x.Next(2) == 0) Comparer(i, "fin"); if (ouverts[i] != null) { ouverts[i].Dispose(); ouverts[i] = null; } }
    }
    public void Partir() { fil = new Thread(Faire); fil.IsBackground = true; fil.Start(); }
    public void Attendre() { if (!fil.Join(600000)) Bloques = 1; }
    public void Relire() { for (int i = 0; i < N; i++) { if (la[i].Length > 0) Comparer(i, "disque"); if (ouverts[i] != null) { ouverts[i].Dispose(); ouverts[i] = null; } } }
}
'@
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
@('create vdisk file=C:\essai\f.vhdx maximum=1700 type=expandable', 'attach vdisk') + ('N', 'P', 'Q', 'S' | ForEach-Object { 'create partition primary size=400'; "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2; Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
$formats = @('N', 'NTFS'), @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS')
foreach ($c in $formats[1..3]) { Voir "$($c[1]) formate" { [Fu]::Formater($dll, "\??\$($c[0]):", $c[1]) } 0 }
# Fichier rallonge sans rien ecrire, garde ouvert le temps d'une validation, puis ferme : sa taille doit rester sur le disque, meme si le dernier acces est en lecture.
$ouverts = foreach ($c in $formats) { foreach ($n in 'seul', 'lecteur') {
    $s = New-Object IO.FileStream "$($c[0]):\$n", 'Create', 'ReadWrite', 'ReadWrite', 1; if ($n -eq 'lecteur') { $s.Write((New-Object byte[] 10000), 0, 10000) }; $s.SetLength(169144); $s
    if ($n -eq 'lecteur') { New-Object IO.FileStream "$($c[0]):\$n", 'Open', 'Read', 'ReadWrite', 1 }
} }
Start-Sleep 8; foreach ($s in $ouverts) { $s.Dispose() }; Start-Sleep 5
Disque 'f' 'detach vdisk' | Out-Null; Start-Sleep 1; Disque 'f' 'attach vdisk' | Out-Null
for ($i = 0; $i -lt 60 -and @($formats | Where-Object { -not (Test-Path "$($_[0]):\seul") }).Count; $i++) { Start-Sleep -Milliseconds 500 }
foreach ($c in $formats) { Voir "$($c[1]) : tailles relues d'un fichier rallonge puis ferme" { "$((Get-Item "$($c[0]):\seul").Length) $((Get-Item "$($c[0]):\lecteur").Length)" } '169144 169144' }
$faux = @{}; $disque = @{}; $fautes = @{}; $gestes = @{}; $projetes = @{}
for ($tour = 1; $tour -le 4; $tour++) {
    $tous = @{}
    foreach ($c in $formats) {
        $l, $f = $c; $t = 1..4 | ForEach-Object { New-Object Tr "${l}:\t$tour$_", ($tour * 10 + $_), 5000 }; $tous[$l] = $t
        foreach ($k in $t) { $k.Partir() }; foreach ($k in $t) { $k.Attendre() }
        $n = ($t | Measure-Object Bloques -Sum).Sum; if ($n) { Voir "$f, tour $tour : $n programme(s) bloque(s) depuis 10 minutes" { $false }; Note "FIN : $script:rate echec(s)"; [Environment]::Exit(1) }
        $projetes[$f] += ($t | Measure-Object Projetes -Sum).Sum
        $n = ($t | Measure-Object Faux -Sum).Sum; $faux[$f] += $n; $fautes[$f] += ($t | Measure-Object Fautes -Sum).Sum; $gestes[$f] += ($t | Measure-Object Gestes -Sum).Sum
        $t | Where-Object { $_.Dit } | ForEach-Object { Note "   $f, tour $tour : $($_.Dit)"; $_.Dit = '' }
    }
    Disque 'f' 'detach vdisk' | Out-Null; Start-Sleep 1; Disque 'f' 'attach vdisk' | Out-Null
    for ($i = 0; $i -lt 60 -and @($formats | Where-Object { -not (Test-Path "$($_[0]):\t$tour`1") }).Count; $i++) { Start-Sleep -Milliseconds 500 }
    foreach ($c in $formats) {
        $l, $f = $c; foreach ($k in $tous[$l]) { $avant = $k.Faux; $k.Relire(); $disque[$f] += $k.Faux - $avant; if ($k.Dit) { Note "   $f, tour $tour, sur le disque : $($k.Dit)" } }
        Remove-Item "${l}:\t*" -Recurse -Force -ErrorAction SilentlyContinue
    }
    Note "tour $tour fini"
}
foreach ($c in $formats) { $f = $c[1]; Voir "$f : $($gestes[$f]) gestes, dont $($projetes[$f]) projections, fichiers faux en memoire, sur le disque, erreurs" { "$($faux[$f]) $($disque[$f]) $($fautes[$f])" } '0 0 0' }
foreach ($c in $formats[1..3]) { Lancer "$Kit\apfshfs-disk.exe" "$($c[0]): /C"; Voir "$($c[1]) : volume sain" { $script:code } 0 }
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

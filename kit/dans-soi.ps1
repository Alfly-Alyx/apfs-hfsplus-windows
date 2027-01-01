# Deplacer un dossier dans lui-meme ou dans un de ses sous-dossiers : refuse comme sur NTFS, et rien ne manque, avant et apres un nouveau montage.
# MoveFileEx directement : cmd et l'Explorateur refusent eux-memes avant le driver. disque.tgz vient des autres essais.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.IO; using System.Threading; using System.Runtime.InteropServices;
public static class Nom {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool MoveFileEx(string de, string vers, uint f);
    public static string Bouger(string de, string vers, uint f) { return MoveFileEx(de, vers, f) ? "fait" : "erreur " + Marshal.GetLastWin32Error(); }
    /* Deux deplacements en meme temps, p dans q et q dans p : un seul au plus peut reussir, et les deux fichiers restent. */
    public static string Croiser(string r, int tours) {
        int deux = 0, un = 0, aucun = 0, perdus = 0; string codes = "";
        for (int i = 0; i < tours; i++) {
            string p = r + "\\p", q = r + "\\q", x = null, y = null; Directory.CreateDirectory(p); Directory.CreateDirectory(q); File.WriteAllText(p + "\\fp", "p"); File.WriteAllText(q + "\\fq", "q");
            using (var top = new ManualResetEvent(false)) {
                var a = new Thread(() => { top.WaitOne(); x = Bouger(p, q + "\\p", 0); }); var b = new Thread(() => { top.WaitOne(); y = Bouger(q, p + "\\q", 0); });
                a.Start(); b.Start(); top.Set(); a.Join(); b.Join();
            }
            if (x == "fait" && y == "fait") deux++; else if (x == "fait" || y == "fait") un++; else aucun++;
            foreach (var z in new[] { x, y }) if (z != "fait" && codes.IndexOf(z) < 0) codes += " " + z;
            if (Directory.GetFiles(r, "f?", SearchOption.AllDirectories).Length != 2) perdus++;
            foreach (var d in new[] { p, q }) for (int k = 0; Directory.Exists(d); k++) try { Directory.Delete(d, true); } catch (IOException) { if (k == 40) throw; Thread.Sleep(25); }
        }
        return "deux " + deux + ", pertes " + perdus + "|un " + un + ", aucun " + aucun + codes;
    }
}
'@
tar -xf "$Kit\disque.tgz" -C C:\essai disque.vhdx
. Poser
# Tout ce que contient la racine de l'essai : chemins, et contenu des fichiers.
function Etat($r) { (@(Get-ChildItem "$r\ds" -Recurse -Force | Where-Object { "$($_.FullName)" -notmatch '\\(lien|jonction)\\' } | ForEach-Object { $_.FullName.Substring($r.Length) + $(if (-not $_.PSIsContainer) { '=' + [IO.File]::ReadAllText($_.FullName) }) } | Sort-Object) -join ' ; ') }
function Preparer($r) {
    [IO.Directory]::CreateDirectory("$r\ds\a\sous\profond\bas") | Out-Null; [IO.Directory]::CreateDirectory("$r\ds\ab") | Out-Null
    foreach ($f in 'a\un', 'a\sous\deux', 'a\sous\profond\trois', 'a\sous\profond\bas\quatre') { [IO.File]::WriteAllText("$r\ds\$f", "contenu de $f") }
    cmd /c "mklink /D `"$r\ds\lien`" a\sous >nul 2>nul"; if (Test-Path "$r\ds\lien") { New-Item -ItemType Junction "$r\ds\jonction" -Target "$r\ds\a\sous" | Out-Null }     # mklink /J n'accepte que NTFS
}
$cas = [ordered]@{
    'dans lui-meme' = 'a', 'a\neuf'; 'sous-dossier direct' = 'a', 'a\sous\a'; 'deux niveaux' = 'a', 'a\sous\profond\a'; 'trois niveaux' = 'a', 'a\sous\profond\bas\neuf'
    'sous-dossier vers plus bas' = 'a\sous', 'a\sous\profond\sous'; 'autre casse' = 'A', 'a\SOUS\x'; 'nom deja pris' = 'a', 'a\sous'; 'par un lien' = 'a', 'lien\x'; 'par une jonction' = 'a', 'jonction\x'
    'nom non valide' = 'a', 'a\sous\x?y'; 'nom non valide, ailleurs' = 'a', 'ab\x|y'
}
$ntfs = @{}
function Essayer($r, $nom) {
    Preparer $r; $avant = Etat $r
    if ($nom -eq 'NTFS') { Note "   $avant" } else { Voir "$nom : arbre prepare" { $avant } $script:arbre }
    foreach ($c in $cas.Keys) {
        if ($c -like 'par un*' -and -not (Test-Path "$r\ds\lien")) { Note "   $nom : pas de liens symboliques"; continue }        # HFS
        foreach ($f in 0, 1) {           # 1 : remplacer
            $x = [Nom]::Bouger("$r\ds\$($cas[$c][0])", "$r\ds\$($cas[$c][1])", $f)
            if ($nom -eq 'NTFS') { $script:ntfs["$c $f"] = $x; Note "   $c, $f : $x" }
            else { Voir "$nom : $c ($f), comme NTFS" { $x } $script:ntfs["$c $f"] }
        }
    }
    Voir "$nom : rien n'a bouge" { Etat $r } $avant
    if ($nom -eq 'NTFS') { $script:arbre = $avant }
    [IO.Directory]::CreateDirectory("$r\croise") | Out-Null; $x = [Nom]::Croiser("$r\croise", 200) -split '\|'; Note "   200 deplacements croises : $($x -join ' ; ')"
    Voir "$nom : deplacements croises, jamais les deux" { $x[0] } 'deux 0, pertes 0'
    # Le nom d'arrivee commence comme celui de depart : ce n'est pas un sous-dossier. Puis retour.
    Voir "$nom : dossier voisin" { "$([Nom]::Bouger("$r\ds\a", "$r\ds\ab\a", 0)) $([IO.File]::ReadAllText("$r\ds\ab\a\sous\profond\bas\quatre")) $([Nom]::Bouger("$r\ds\ab\a", "$r\ds\a", 0))" } 'fait contenu de a\sous\profond\bas\quatre fait'
}
Note '== NTFS, repere'; Essayer 'C:\essai' 'NTFS'
Disque disque 'attach vdisk' | Out-Null; Start-Sleep 5
$vus = @{}
foreach ($i in [IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady -and $_.DriveFormat -in 'APFS', 'HFS+', 'HFS' }) {
    $d = $i.Name.Substring(0, 2); $nom = "$($i.DriveFormat) $d"; Note "== $nom"
    if ($i.DriveFormat -eq 'HFS') { $garde = $script:arbre; $script:arbre = $null; Preparer $d; $script:arbre = Etat $d; Essayer $d $nom; $script:arbre = $garde } else { Essayer $d $nom }
    $vus[$d] = Etat $d
}
Voir 'trois formats essayes' { @($vus.Keys | ForEach-Object { [IO.DriveInfo]::new($_).DriveFormat } | Sort-Object -Unique).Count } 3
Disque disque 'detach vdisk' | Out-Null; Start-Sleep 2; Disque disque 'attach vdisk' | Out-Null; Start-Sleep 5
foreach ($d in @($vus.Keys)) {
    Voir "$d : tout est la apres un nouveau montage" { Etat $d } $vus[$d]
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d : volume sain" { $script:code } 0
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

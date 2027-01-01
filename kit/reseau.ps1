# Volumes partages sur le reseau par Windows : la racine et un dossier, ouverts par \\localhost. Lister, lire, creer, modifier, renommer, supprimer,
# verrouiller, suivre les changements, copier une arborescence. Ce que le partage fait est relu en local. NTFS comme repere : memes demandes, memes reponses attendues.
# Client et serveur sont la meme machine : le protocole et le serveur de fichiers de Windows sont les vrais, pas le cable.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\fenetres.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("`nAdd-Type @'") + 12; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.Text; using System.Threading; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class Rs {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool MoveFileEx(string de, string vers, uint f);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool ReplaceFile(string a, string b, string c, uint f, IntPtr x, IntPtr y);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateHardLink(string n, string v, IntPtr a);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool GetDiskFreeSpaceEx(string d, out long a, out long b, out long c);
    static string Err() { return "erreur " + Marshal.GetLastWin32Error(); }
    public static string Dit(Exception e) { while (e.InnerException != null) e = e.InnerException; return "refus " + (Marshal.GetHRForException(e) & 0xffff); }
    public static string Deplacer(string a, string b, bool remplace) { return MoveFileEx(a, b, remplace ? 1u : 0u) ? "fait" : Err(); }
    public static string Remplacer(string a, string b) { return ReplaceFile(a, b, a + ".ancien", 0, IntPtr.Zero, IntPtr.Zero) ? "fait" : Err(); }
    public static string Lien(string n, string v) { return CreateHardLink(n, v, IntPtr.Zero) ? "fait" : Err(); }
    public static string Place(string d) { long a, b, c; return GetDiskFreeSpaceEx(d + "\\", out a, out b, out c) ? b + " " + c : Err(); }
    /* Tous les noms, tailles comprises, tels que le chemin les donne. */
    public static string Noms(string d) {
        try { var l = new List<string>(); foreach (var i in new DirectoryInfo(d).EnumerateFileSystemInfos("*", SearchOption.AllDirectories)) l.Add(i.FullName.Substring(d.Length) + ((i.Attributes & FileAttributes.Directory) != 0 ? "\\" : " " + ((FileInfo)i).Length)); l.Sort(StringComparer.Ordinal); return l.Count + "\n" + string.Join("\n", l.ToArray()); }
        catch (Exception e) { return Dit(e); }
    }
    /* Deux acces par le partage : une zone verrouillee par l'un est refusee a l'autre, puis rendue. */
    public static string Verrou(string f) {
        try {
            using (var a = new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite)) using (var b = new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite)) {
                string r; a.Lock(0, 4096); try { b.Lock(0, 10); r = "accorde deux fois"; } catch (IOException) { r = "refuse"; } a.Unlock(0, 4096); b.Lock(0, 10); b.Unlock(0, 10); return r + ", puis accorde";
            }
        } catch (Exception e) { return Dit(e); }
    }
    public static string Partage(string f) { try { using (var a = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.None)) try { using (var b = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) return "ouvert deux fois"; } catch (IOException e) { return Dit(e); } } catch (Exception e) { return Dit(e); } }
    /* Un changement fait en local est annonce a qui regarde par le partage. */
    public static string Suivre(string partage, string local) {
        try {
            var vus = new List<string>(); using (var w = new FileSystemWatcher(partage)) {
                w.Created += delegate(object s, FileSystemEventArgs e) { lock (vus) vus.Add("cree " + e.Name); }; w.Deleted += delegate(object s, FileSystemEventArgs e) { lock (vus) vus.Add("efface " + e.Name); };
                w.Renamed += delegate(object s, RenamedEventArgs e) { lock (vus) vus.Add("renomme " + e.OldName + " " + e.Name); }; w.EnableRaisingEvents = true; Thread.Sleep(500);
                File.WriteAllText(local + "\\suivi", "x"); Thread.Sleep(300); File.Move(local + "\\suivi", local + "\\suivi2"); Thread.Sleep(300); File.Delete(local + "\\suivi2"); Thread.Sleep(1500);
            }
            lock (vus) return string.Join(", ", vus.ToArray());
        } catch (Exception e) { return Dit(e); }
    }
    /* Modifie au milieu, allonge, raccourcit. */
    public static string Modifier(string f, byte[] b) {
        try {
            using (var s = new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.Read)) { s.Position = 100001; s.Write(b, 0, 70000); s.Position = s.Length; s.Write(b, 0, 12345); }
            using (var s = new FileStream(f, FileMode.Append, FileAccess.Write)) s.Write(b, 5, 999); using (var s = new FileStream(f, FileMode.Open, FileAccess.Write)) s.SetLength(s.Length - 5000); return "fait";
        } catch (Exception e) { return Dit(e); }
    }
}
'@
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $mdp = 'Essai partage 42'; Start-Service LanmanServer, LanmanWorkstation -ErrorAction SilentlyContinue
$formats = @('N', 'NTFS'), @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS+'), @('T', 'HFS'), @('X', 'APFSCRYPT')
@('create vdisk file=C:\essai\n.vhdx maximum=1100 type=expandable', 'attach vdisk', 'convert gpt') + ($formats | ForEach-Object { 'create partition primary size=150'; "assign letter=$($_[0])" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2; Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
function Tente([scriptblock]$quoi) { try { & $quoi } catch { [Rs]::Dit($_.Exception) } }
$e = [char]0xE9; $gros = Octets 5000000 7; $moi = "$env:COMPUTERNAME\$env:USERNAME"
[IO.Directory]::CreateDirectory('C:\essai\arbre\un\deux') | Out-Null; 0..60 | ForEach-Object { [IO.File]::WriteAllBytes("C:\essai\arbre\un\deux\f$_.bin", (Octets (1 + 997 * $_) $_)) }; [IO.File]::WriteAllText("C:\essai\arbre\un\$e long nom de fichier, avec espaces.txt", 'accents')
function Essayer($f, $ou, $r, $d) {       # $r : chemin du partage ; $d : le meme endroit en local
    $q = "$f, $ou"
    [IO.Directory]::CreateDirectory("$d\plein\sous dossier") | Out-Null; 0..399 | ForEach-Object { [IO.File]::WriteAllText("$d\plein\fichier numero $_.txt", 'x' * ($_ % 50)) }; [IO.File]::WriteAllText("$d\plein\sous dossier\$e.txt", 'accents'); [IO.File]::WriteAllBytes("$d\lu.bin", $gros)
    # Lister
    Voir "$q : liste complete, comme en local" { $x = [Rs]::Noms("$r\plein"); "$($x.Split("`n")[0]) $($x -ceq [Rs]::Noms("$d\plein"))" } '402 True'
    Voir "$q : le partage lui-meme se liste" { $x = @(Tente { [IO.Directory]::GetFileSystemEntries("$r\") } | ForEach-Object { Split-Path $_ -Leaf }); "$($x -contains 'plein') $($x -contains 'lu.bin')" } 'True True'
    Voir "$q : dir de cmd" { @(cmd /c dir /b /a "$r\plein" 2>&1).Count } 401
    Voir "$q : dir avec un filtre" { @(cmd /c dir /b "$r\plein\*numero 39?.txt" 2>&1).Count } 10
    Voir "$q : dir sans resultat" { "$(cmd /c "dir /b `"$r\plein\*.rien`" 2>&1") $LASTEXITCODE" -match ' 1$' }
    Voir "$q : liste par l'Explorateur" { $s = New-Object -ComObject Shell.Application; $s.Namespace("$r\plein").Items().Count } 401
    Voir "$q : un nom absent" { Tente { [IO.File]::ReadAllText("$r\plein\absent.txt") } } 'refus 2'
    Voir "$q : taille et place libre du disque" { $x = [Rs]::Place($r); "$($x -eq [Rs]::Place($d))" }
    # Lire, creer, modifier
    Voir "$q : 5 Mo lus" { (Hache "$r\lu.bin") -eq (Hache "$d\lu.bin") }
    Voir "$q : creer un fichier de 5 Mo" { Tente { [IO.File]::WriteAllBytes("$r\ecrit.bin", $gros); "$((Hache "$d\ecrit.bin") -eq (Hache "$d\lu.bin"))" } }
    [IO.File]::WriteAllBytes('C:\essai\temoin.bin', $gros); [Rs]::Modifier('C:\essai\temoin.bin', $gros) | Out-Null
    Voir "$q : modifier au milieu, allonger, raccourcir" { "$([Rs]::Modifier("$r\ecrit.bin", $gros)) $((Hache "$d\ecrit.bin") -eq (Hache 'C:\essai\temoin.bin'))" } 'fait True'
    Voir "$q : change en local, relu par le partage" { [IO.File]::WriteAllText("$d\vu.txt", 'un'); $x = [IO.File]::ReadAllText("$r\vu.txt"); [IO.File]::WriteAllText("$d\vu.txt", 'deux, plus long'); "$x $([IO.File]::ReadAllText("$r\vu.txt"))" } 'un deux, plus long'
    Voir "$q : sans cache" { [Cle]::Direct("$r\direct.bin", 1048576, 65536) } 'fait'
    Voir "$q : dates et attributs" { Tente { [IO.File]::SetLastWriteTimeUtc("$r\vu.txt", [datetime]'2020-02-03 04:05:06'); [IO.File]::SetAttributes("$r\vu.txt", 'Hidden, ReadOnly'); "$([IO.File]::GetLastWriteTimeUtc("$d\vu.txt").ToString('s')) $([IO.File]::GetAttributes("$d\vu.txt") -replace ', Archive|Archive, ')"; [IO.File]::SetAttributes("$r\vu.txt", 'Normal') } } '2020-02-03T04:05:06 ReadOnly, Hidden'
    # Renommer
    Voir "$q : renommer un fichier" { "$([Rs]::Deplacer("$r\vu.txt", "$r\renomm$e.txt", $false)) $(Test-Path "$d\vu.txt") $([IO.File]::ReadAllText("$d\renomm$e.txt"))" } 'fait False deux, plus long'
    Voir "$q : changer la casse seulement" { "$([Rs]::Deplacer("$r\renomm$e.txt", "$r\Renomm$e.TXT", $false)) $(@([IO.Directory]::GetFiles("$d\", 'renomm*')) | ForEach-Object { Split-Path $_ -Leaf })" } "fait Renomm$e.TXT"
    Voir "$q : renommer sur un fichier present, refuse puis remplace" { [IO.File]::WriteAllText("$r\neuf.txt", 'neuf'); "$([Rs]::Deplacer("$r\neuf.txt", "$r\renomm$e.txt", $false)), $([Rs]::Deplacer("$r\neuf.txt", "$r\renomm$e.txt", $true)) $([IO.File]::ReadAllText("$d\renomm$e.txt"))" } 'erreur 183, fait neuf'
    Voir "$q : enregistrer comme un logiciel de bureau (ReplaceFile)" { [IO.File]::WriteAllText("$r\doc.txt", 'ancien'); [IO.File]::WriteAllText("$r\doc.tmp", 'nouveau'); "$([Rs]::Remplacer("$r\doc.txt", "$r\doc.tmp")) $([IO.File]::ReadAllText("$d\doc.txt")) $([IO.File]::ReadAllText("$d\doc.txt.ancien"))" } 'fait nouveau ancien'
    Voir "$q : renommer et deplacer un dossier" { Tente { [IO.Directory]::CreateDirectory("$r\d1\dedans") | Out-Null; [IO.File]::WriteAllText("$r\d1\dedans\x", 'x'); [IO.Directory]::Move("$r\d1", "$r\plein\d2"); "$(Test-Path "$d\d1") $(Test-Path "$d\plein\d2\dedans\x")" } } 'False True'
    # Plusieurs programmes
    Voir "$q : zone verrouillee" { [Rs]::Verrou("$r\lu.bin") } 'refuse, puis accorde'
    Voir "$q : ouvert seul, refuse aux autres" { [Rs]::Partage("$r\lu.bin") } 'refus 32'
    Voir "$q : changements suivis" { [Rs]::Suivre("$r\plein", "$d\plein") } 'cree suivi, renomme suivi suivi2, efface suivi2'
    # Arborescences
    Voir "$q : robocopy vers le partage" { robocopy C:\essai\arbre "$r\arbre" /E /R:0 /W:0 /NP /NFL /NDL | Out-Null; "$LASTEXITCODE $(([Rs]::Noms("$d\arbre")) -ceq [Rs]::Noms('C:\essai\arbre')) $((Hache "$d\arbre\un\deux\f60.bin") -eq (Hache 'C:\essai\arbre\un\deux\f60.bin'))" } '1 True True'
    Voir "$q : robocopy, rien a refaire" { robocopy C:\essai\arbre "$r\arbre" /E /R:0 /W:0 /NP /NFL /NDL | Out-Null; $LASTEXITCODE } 0
    Voir "$q : robocopy depuis le partage" { robocopy "$r\arbre" C:\essai\retour /E /R:0 /W:0 /NP /NFL /NDL | Out-Null; $c = $LASTEXITCODE; $n = [Rs]::Noms('C:\essai\retour') -ceq [Rs]::Noms('C:\essai\arbre'); [IO.Directory]::Delete('C:\essai\retour', $true); "$c $n" } '1 True'
    $script:lien = [Rs]::Lien("$r\lien.bin", "$r\lu.bin"); Note "   $q : lien physique par le partage : $script:lien"
    Note "   $q : droits : $(Tente { (Get-Acl "$r\lu.bin").AccessToString -replace '\s+', ' ' })"
    # Supprimer
    Voir "$q : dossier plein, suppression simple refusee" { Tente { [IO.Directory]::Delete("$r\arbre", $false); 'efface' } } 'refus 145'
    Voir "$q : supprimer un dossier et son contenu" { Tente { [IO.Directory]::Delete("$r\arbre", $true); Test-Path "$d\arbre" } } 'False'
    Voir "$q : supprimer un fichier" { Tente { [IO.File]::Delete("$r\ecrit.bin"); Test-Path "$d\ecrit.bin" } } 'False'
    [IO.File]::WriteAllText("$r\reste.txt", 'reste')
}
foreach ($c in $formats) {
    $l, $f = $c; $d = "${l}:"; Note "== $f"
    if ($f -eq 'APFSCRYPT') { Voir "$f formate" { Formater "$d /fs:APFSCRYPT /q /v:Coffre /y" @($mdp, $mdp) } 0; [Cle]::Ouvrir("$d\", $mdp) | Out-Null }
    elseif ($f -ne 'NTFS') { Voir "$f formate" { [Fu]::Formater($dll, "\??\$d", $f) } 0 }
    [IO.Directory]::CreateDirectory("$d\dossier partag$e") | Out-Null
    Voir "$f : partager la racine et un dossier" { Tente { $null = New-SmbShare -Name "racine$l" -Path "$d\" -FullAccess $moi -ErrorAction Stop; $null = New-SmbShare -Name "dossier$l" -Path "$d\dossier partag$e" -FullAccess $moi -ErrorAction Stop; $null = New-SmbShare -Name "lecture$l" -Path "$d\" -ReadAccess $moi -ErrorAction Stop; 'fait' } } 'fait'
    Essayer $f 'racine' "\\localhost\racine$l" $d
    Essayer $f 'dossier' "\\localhost\dossier$l" "$d\dossier partag$e"
    Voir "$f : partage en lecture seule" { "$([IO.File]::ReadAllText("\\localhost\lecture$l\reste.txt")) $(Tente { [IO.File]::WriteAllText("\\localhost\lecture$l\non.txt", 'x'); 'ecrit' }) $(Tente { [IO.File]::Delete("\\localhost\lecture$l\reste.txt"); 'efface' }) $(Test-Path "$d\reste.txt")" } 'reste refus 5 refus 5 True'
    Voir "$f : lecteur reseau" { $null = net use Z: "\\localhost\racine$l" /persistent:no 2>&1; $x = "$((Get-CimInstance Win32_LogicalDisk -Filter "DeviceID='Z:'").DriveType) $(Get-Content Z:\reste.txt)"; $null = net use Z: /delete /y 2>&1; $x } '4 reste'
}
# Le disque part et revient : le partage doit servir de nouveau, sans rien refaire.
Disque 'n' 'detach vdisk' | Out-Null; Start-Sleep 2
Note "   disque parti : NTFS $([Rs]::Noms('\\localhost\dossierN').Split("`n")[0]), APFS $([Rs]::Noms('\\localhost\dossierP').Split("`n")[0]), HFS+ $([Rs]::Noms('\\localhost\dossierQ').Split("`n")[0])"
Disque 'n' 'attach vdisk' | Out-Null; Start-Sleep 5; [Cle]::Ouvrir('X:\', $mdp) | Out-Null
foreach ($c in $formats) {
    $l, $f = $c; $d = "${l}:"
    Voir "$f : disque remis, partages de nouveau utilisables" { "$(Tente { [IO.File]::ReadAllText("\\localhost\racine$l\reste.txt") }) $(Tente { [IO.File]::WriteAllText("\\localhost\dossier$l\apres.txt", 'apres'); [IO.File]::ReadAllText("$d\dossier partag$e\apres.txt") }) $(([Rs]::Noms("\\localhost\dossier$l")) -ceq [Rs]::Noms("$d\dossier partag$e"))" } 'reste apres True'
}
Get-SmbShare | Where-Object Name -match '^(racine|dossier|lecture)' | Remove-SmbShare -Force
foreach ($c in $formats[1..5]) { Lancer "$Kit\apfshfs-disk.exe" "$($c[0]): /C"; Voir "$($c[1]) : volume sain" { $script:code } 0 }
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

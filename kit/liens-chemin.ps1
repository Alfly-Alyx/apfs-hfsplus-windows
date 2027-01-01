# Renommer, deplacer et lier quand le dossier d'arrivee est atteint par un lien : lien symbolique (relatif, absolu), jonction, alias du Finder,
# dossier HFS+ a plusieurs noms. Memes gestes sur NTFS, pour repere. disque.tgz et dossiers.tgz viennent des autres essais.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Nom {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateHardLink(string neuf, string deja, IntPtr a);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool MoveFileEx(string de, string vers, uint f);
    static string R(bool b) { return b ? "fait" : "erreur " + Marshal.GetLastWin32Error(); }
    public static string Lier(string neuf, string deja) { return R(CreateHardLink(neuf, deja, IntPtr.Zero)); }
    /* Sans copie : un vrai changement de nom, ou un refus. remplacer : 1 */
    public static string Bouger(string de, string vers, uint f) { return R(MoveFileEx(de, vers, f)); }
}
'@
tar -xf "$Kit\disque.tgz" -C C:\essai disque.vhdx; tar -xf "$Kit\dossiers.tgz" -C C:\essai
. Poser
function Lu($f) { try { [IO.File]::ReadAllText($f) } catch { 'absent' } }
function Ecrire($f, $t) { [IO.File]::WriteAllText($f, $t) }
# $lien mene au dossier $vrai ; $depart est un dossier ordinaire du meme volume.
function Essayer($quoi, $lien, $vrai, $depart) {
    Voir "$quoi : c'est bien un lien, et il mene au dossier" { Ecrire "$vrai\temoin" 'oui'; "$([bool]([IO.File]::GetAttributes($lien) -band 1024)) $(Lu "$lien\temoin")" } 'True oui'
    Ecrire "$depart\a" 'a'; cmd /c "move `"$depart\a`" `"$lien\b`" >nul 2>nul"; Voir "$quoi, move a lien\b" { "$LASTEXITCODE $(Lu "$vrai\b") $(Lu "$depart\a")" } '0 a absent'
    Ecrire "$depart\a2" 'a2'; cmd /c "move `"$depart\a2`" `"$lien`" >nul 2>nul"; Voir "$quoi, move a lien" { "$LASTEXITCODE $(Lu "$vrai\a2") $(Test-Path $lien\temoin)" } '0 a2 True'
    cmd /c "ren `"$lien\b`" c >nul 2>nul"; Voir "$quoi, ren lien\b c" { "$LASTEXITCODE $(Lu "$vrai\c") $(Lu "$vrai\b")" } '0 a absent'
    Voir "$quoi, renommer sans copie possible" { "$([Nom]::Bouger("$lien\c", "$lien\d", 0)) $(Lu "$vrai\d")" } 'fait a'
    Ecrire "$depart\e" 'e'; Voir "$quoi, remplacer un fichier" { "$([Nom]::Bouger("$depart\e", "$lien\d", 1)) $(Lu "$vrai\d") $(Lu "$depart\e")" } 'fait e absent'
    Ecrire "$depart\e" 'e'; Voir "$quoi, existe deja" { "$([Nom]::Bouger("$depart\e", "$lien\d", 0)) $(Lu "$vrai\d")" } 'erreur 183 e'; Remove-Item "$depart\e"
    Voir "$quoi, ressortir par le lien" { "$([Nom]::Bouger("$lien\d", "$depart\sorti", 0)) $(Lu "$depart\sorti") $(Lu "$vrai\d")" } 'fait e absent'
    # HFS n'a pas de liens physiques.
    if ("$([IO.DriveInfo]::new($vrai.Substring(0, 2)).DriveFormat)" -eq 'HFS') { Voir "$quoi, lien physique refuse" { [Nom]::Lier("$lien\h", "$depart\sorti") } 'erreur 50'; Ecrire "$vrai\h" 'e' } else {
    Voir "$quoi, lien physique vers lien\h" { "$([Nom]::Lier("$lien\h", "$depart\sorti")) $(Lu "$vrai\h")" } 'fait e'
    Voir "$quoi, lien physique depuis lien\h" { "$([Nom]::Lier("$depart\h2", "$lien\h")) $(Lu "$depart\h2")" } 'fait e' }
    [IO.Directory]::CreateDirectory("$depart\dos") | Out-Null; Ecrire "$depart\dos\x" 'x'
    Voir "$quoi, deplacer un dossier" { "$([Nom]::Bouger("$depart\dos", "$lien\dos2", 0)) $(Lu "$vrai\dos2\x")" } 'fait x'
    [IO.Directory]::CreateDirectory("$vrai\sous dossier") | Out-Null; Ecrire "$depart\p" 'p'
    Voir "$quoi, plus loin que le lien" { "$([Nom]::Bouger("$depart\p", "$lien\sous dossier\un nom long d'arrivee", 0)) $(Lu "$vrai\sous dossier\un nom long d'arrivee")" } "fait p"
    Voir "$quoi, dossier d'arrivee absent" { Ecrire "$depart\q" 'q'; "$([Nom]::Bouger("$depart\q", "$lien\pas la\q", 0)) $(Lu "$depart\q")" } 'erreur 3 q'
    Remove-Item "$depart\*", "$vrai\temoin", "$vrai\a2", "$vrai\h", "$vrai\dos2", "$vrai\sous dossier" -Recurse -Force -ErrorAction SilentlyContinue
}
function Ordinaires($racine) {
    [IO.Directory]::CreateDirectory("$racine\lc\vrai") | Out-Null; [IO.Directory]::CreateDirectory("$racine\lc\depart") | Out-Null
    cmd /c "mklink /D $racine\lc\relatif vrai >nul & mklink /D $racine\lc\absolu $racine\lc\vrai >nul"; New-Item -ItemType Junction "$racine\lc\jonction" -Target "$racine\lc\vrai" | Out-Null
    foreach ($l in 'relatif', 'absolu', 'jonction') { Essayer $l "$racine\lc\$l" "$racine\lc\vrai" "$racine\lc\depart" }
    cmd /c "mklink /D $racine\lc\double relatif >nul"; Essayer 'lien vers un lien' "$racine\lc\double" "$racine\lc\vrai" "$racine\lc\depart"
}
Note '== NTFS, repere'; Ordinaires 'C:\essai'
Disque disque 'attach vdisk' | Out-Null; Start-Sleep 5
foreach ($i in [IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady -and $_.DriveFormat -in 'APFS', 'HFS+', 'HFS' }) {
    $d = $i.Name.Substring(0, 2); Note "== $($i.DriveFormat) sur $d"
    if ($i.DriveFormat -ne 'HFS') { Ordinaires $d } else { [IO.Directory]::CreateDirectory("$d\lc\depart") | Out-Null }
    Essayer 'alias du Finder' "$d\Alias du dossier" "$d\alias\Sous Dossier" "$d\lc\depart"
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir 'volume sain' { $script:code } 0
}
foreach ($n in (Get-ChildItem C:\essai\dl*.vhdx).BaseName) {
    $deja = [IO.DriveInfo]::GetDrives().Name; Disque $n 'attach vdisk' | Out-Null; Start-Sleep 5
    $d = "$([IO.DriveInfo]::GetDrives().Name | Where-Object { $_ -notin $deja })".Substring(0, 2); Note "== $n sur $d, dossier a plusieurs noms"
    $vrai = (Get-Item -LiteralPath "$d\copie 1\Users\alice" -Force).Target; Note "   vrai dossier : $vrai"
    [IO.Directory]::CreateDirectory("$d\lc\depart") | Out-Null
    Essayer 'dossier a plusieurs noms' "$d\copie 1\Users\alice" "$d\copie 2\Users\alice" "$d\lc\depart"
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir 'volume sain' { $script:code } 0
}
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

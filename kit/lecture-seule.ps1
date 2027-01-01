# Fichiers en lecture seule : chaque geste doit rendre la meme erreur, et laisser le meme etat, que sur NTFS.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\ras-bord.ps1"); $a = $source.IndexOf("Add-Type @'") + 11; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Ro {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool DeleteFile(string n);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool RemoveDirectory(string n);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool MoveFileEx(string a, string b, uint f);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateHardLink(string a, string b, IntPtr x);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CopyFile(string a, string b, bool x);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFileInformationByHandle(SafeFileHandle h, int c, ref int i, int l);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetEndOfFile(SafeFileHandle h);
    static int E(bool b) { return b ? 0 : Marshal.GetLastWin32Error(); }
    static string Ouvrir(string f, uint a, uint d, uint o) { using (var h = CreateFile(f, a, 7, IntPtr.Zero, d, o, IntPtr.Zero)) return h.IsInvalid ? "" + Marshal.GetLastWin32Error() : "0"; }
    static string Marquer(string f, int c, int v) { using (var h = CreateFile(f, 0x10000, 7, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); return "" + E(SetFileInformationByHandle(h, c, ref v, c == 4 ? 1 : 4)); } }
    static string Lire(string f) { if (!File.Exists(f)) return "absent"; return File.ReadAllText(f) + ((File.GetAttributes(f) & FileAttributes.ReadOnly) != 0 ? " lecture seule" : " normal"); }
    static string Ecrire_deja(string f) { File.SetAttributes(f, FileAttributes.Normal); using (var h = CreateFile(f, 0xC0000000, 7, IntPtr.Zero, 3, 0, IntPtr.Zero)) { File.SetAttributes(f, FileAttributes.ReadOnly); int n; string r = "" + E(WriteFile(h, new byte[] { 65 }, 1, out n, IntPtr.Zero)); return r + " " + E(SetEndOfFile(h)); } }
    delegate string Geste(string f, string g);
    public static string[] Tout(string r) {
        var l = new List<KeyValuePair<string, Geste>>(); Action<string, Geste> dire = delegate(string n, Geste x) { l.Add(new KeyValuePair<string, Geste>(n, x)); };
        dire("ouvrir pour lire", delegate(string f, string g) { return Ouvrir(f, 0x80000000, 3, 0); });
        dire("ouvrir pour ecrire", delegate(string f, string g) { return Ouvrir(f, 0x40000000, 3, 0); });
        dire("ouvrir pour ajouter", delegate(string f, string g) { return Ouvrir(f, 4, 3, 0); });
        dire("ouvrir pour changer les attributs", delegate(string f, string g) { return Ouvrir(f, 0x100, 3, 0); });
        dire("ouvrir avec tous les droits possibles", delegate(string f, string g) { return Ouvrir(f, 0x2000000, 3, 0); });
        dire("ecraser", delegate(string f, string g) { return Ouvrir(f, 0x40000000, 2, 0x80); });
        dire("vider", delegate(string f, string g) { return Ouvrir(f, 0x40000000, 5, 0); });
        dire("supprimer", delegate(string f, string g) { return "" + E(DeleteFile(f)); });
        dire("supprimer a la fermeture", delegate(string f, string g) { return Ouvrir(f, 0x10000, 3, 0x04000000); });
        dire("marquer a supprimer", delegate(string f, string g) { return Marquer(f, 4, 1); });
        dire("marquer a supprimer, POSIX", delegate(string f, string g) { return Marquer(f, 21, 3); });
        dire("marquer a supprimer, lecture seule ignoree", delegate(string f, string g) { return Marquer(f, 21, 0x13); });
        dire("renommer", delegate(string f, string g) { return "" + E(MoveFileEx(f, f + "x", 0)) + " " + Lire(f + "x"); });
        dire("remplacer par renommage", delegate(string f, string g) { return "" + E(MoveFileEx(g, f, 1)) + " " + Lire(g); });
        dire("remplacer par copie", delegate(string f, string g) { return "" + E(CopyFile(g, f, false)); });
        dire("lien physique, puis le supprimer", delegate(string f, string g) { return E(CreateHardLink(f + "l", f, IntPtr.Zero)) + " " + E(DeleteFile(f + "l")); });
        dire("ecrire par un fichier deja ouvert", delegate(string f, string g) { return Ecrire_deja(f); });
        dire("supprimer le dossier", delegate(string f, string g) { return "" + E(RemoveDirectory(Path.GetDirectoryName(f))); });
        dire("rendre normal, puis supprimer", delegate(string f, string g) { File.SetAttributes(f, FileAttributes.Normal); return "" + E(DeleteFile(f)); });
        var s = new List<string>(); int i = 0;
        foreach (var k in l) { string d = r + "\\ro" + i++; Directory.CreateDirectory(d); string f = d + "\\f", g = d + "\\g"; File.WriteAllText(f, "ancien"); File.WriteAllText(g, "nouveau"); File.SetAttributes(f, FileAttributes.ReadOnly);
            string x; try { x = k.Value(f, g); } catch (Exception e) { x = e.GetType().Name + " " + (e.HResult & 0xffff); } s.Add(k.Key + " : " + x + " ; " + Lire(f)); }
        return s.ToArray();
    }
}
'@
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $t0 = Get-Date; $tous = @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS')
@('create vdisk file=C:\essai\l.vhdx maximum=420 type=expandable', 'attach vdisk') + ('N', 'P', 'Q', 'S' | ForEach-Object { 'create partition primary size=100'; "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2; Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
$n = [Ro]::Tout('N:'); $n | ForEach-Object { Note "   NTFS, $_" }
foreach ($c in $tous) {
    $l, $f = $c; $d = "${l}:"; Voir "$f formate" { [Ras]::Formater($dll, "\??\$d", $f) } 0; $r = [Ro]::Tout($d)
    for ($i = 0; $i -lt $n.Count; $i++) {
        # Limite connue : la demande etendue de Windows 10 n'est pas offerte, comme sur FAT32 ; elle est refusee sans rien supprimer.
        if ($n[$i] -match '^marquer a supprimer, ') { Voir "$f, $($n[$i].Split(':')[0]): rien n'est supprime" { $r[$i] -match ' : (5|87) ; ancien lecture seule$' }; Note "   $($r[$i])" } elseif ($f -eq 'HFS' -and $n[$i] -match '^lien physique') { Voir 'HFS, liens physiques : ce format n en a pas' { $r[$i] -match ' : 50 2 ; ancien lecture seule$' } } else { Voir "$f, comme NTFS" { $r[$i] } $n[$i] }
    }
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f : volume sain" { $script:code } 0
}
Voir 'aucun evenement 55' { Evenements $t0 } 0
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

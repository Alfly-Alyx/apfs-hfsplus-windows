# Lien ouvert avec un « \ » a la fin, ou traverse : Windows garde 80 octets (etiquette IoFc) a chaque ouverture si le driver ne compte pas ce « \ »
# dans la longueur qui reste (constat de XFS). NTFS passe les memes gestes, comme repere.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("Add-Type @'") + 11; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Barre {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    public static string Ouvrir(string n, int fois) { int bon = 0, code = 0; for (int i = 0; i < fois; i++) using (SafeFileHandle h = CreateFile(n, 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) if (h.IsInvalid) code = Marshal.GetLastWin32Error(); else bon++; return bon + " " + code; }
}
'@
function Contextes { $v = $null; if ([Fu]::Etiquettes().TryGetValue('IoFc', [ref]$v)) { $v[1] } else { 0 } }
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
@('create vdisk file=C:\essai\b.vhdx maximum=420 type=expandable', 'attach vdisk') + ('N', 'P', 'Q', 'S' | ForEach-Object { 'create partition primary size=100'; "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2; Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
foreach ($c in @('N', 'NTFS'), @('P', 'APFS'), @('Q', 'HFS+ journaled')) {     # HFS n'a pas de liens
    $l, $f = $c; $d = "${l}:"; Note "== $f"; if ($f -ne 'NTFS') { Voir "$f formate" { [Fu]::Formater($dll, "\??\$d", $f) } 0 }
    New-Item "$d\vrai\sous" -ItemType Directory -Force | Out-Null; Set-Content "$d\vrai\sous\mot.txt" ok
    cmd /c mklink /d "$d\lien" vrai | Out-Null; cmd /c mklink /d "$d\vrai\haut" '..\vrai\sous' | Out-Null; New-Item -ItemType Junction "$d\jonction" -Target "$d\vrai" -ErrorAction SilentlyContinue | Out-Null
    foreach ($n in 'lien', 'lien\', 'lien\sous', 'lien\sous\', 'lien\haut\', 'lien\haut\mot.txt', 'jonction\', 'jonction\sous\') {
        $null = [Barre]::Ouvrir("$d\$n", 20); $v0 = Contextes; $r = [Barre]::Ouvrir("$d\$n", 2000); $v1 = Contextes
        if ($f -eq 'NTFS') { Note "   $n : $r, IoFc $v0 puis $v1 octets" } else { Voir "$f, $n : ouvert 2000 fois, rien de garde ($v0 puis $v1 octets)" { "$r $(($v1 - $v0) -lt 8000)" } '2000 0 True' }
    }
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

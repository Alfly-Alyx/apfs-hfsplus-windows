# Une page du cache que le driver ne peut pas ecrire : que devient-elle ? (kit ESSAI, valeur Page du service : ce que repond toute ecriture de page.)
# 1. Memoire refusee pendant trois secondes : le driver insiste, rien ne doit se perdre.
# 2. Mesure, sans attente : ce que Windows fait de la page selon la reponse qu'il recoit. Trois chemins : vidage demande, ecriture paresseuse, projection.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
foreach ($k in 'ras-bord', 'faim') { $source = [IO.File]::ReadAllText("$Kit\$k.ps1"); $a = $source.IndexOf("`nAdd-Type @'") + 12; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a) }
Add-Type @'
using System; using System.Threading; using Microsoft.Win32;
public static class Pg {
    public static void Mettre(uint v) { Registry.SetValue("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Services\\apfshfsd", "Page", unchecked((int)v), RegistryValueKind.DWord); Thread.Sleep(400); }
    public static void Oter(int ms) { Thread t = new Thread(delegate() { Thread.Sleep(ms); Mettre(0); }); t.IsBackground = true; t.Start(); }
}
'@
. Poser
New-Item HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -Force | Out-Null
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $tous = @('P', 'APFS'), @('Q', 'HFS+ journaled')
@('create vdisk file=C:\essai\f.vhdx maximum=600 type=expandable', 'attach vdisk') + @('P', 'Q' | ForEach-Object { 'create partition primary size=290', "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
foreach ($c in $tous) { Voir "$($c[1]) formate" { [Ras]::Formater($dll, "\??\$($c[0]):", $c[1]) } 0 }
function Rebrancher { Disque 'f' 'detach vdisk' | Out-Null; Start-Sleep 1; Disque 'f' 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 60 -and @('P', 'Q' | Where-Object { -not (Test-Path "${_}:\") }).Count; $i++) { Start-Sleep -Milliseconds 500 }; Start-Sleep 1 }
function Annonces($t) { (Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 50, 57, 140, 137; StartTime = $t } -ErrorAction SilentlyContinue | Group-Object Id | ForEach-Object { "$($_.Name) x$($_.Count)" }) -join ', ' }
$cas = @('memoire refusee 3 s, le driver insiste', 0xC000009Al, 3000, $true), @('reponse C000009A (INSUFFICIENT_RESOURCES)', 0xE000009Al, 3000, $false),
       @('reponse C0000017 (NO_MEMORY)', 0xE0000017l, 3000, $false), @('reponse C0000054 (FILE_LOCK_CONFLICT)', 0xE0000054l, 3000, $false), @('reponse C0000185 (IO_DEVICE_ERROR)', 0xE0000185l, 3000, $false)
foreach ($c in $tous) {
    $l, $f = $c; $d = "${l}:"
    foreach ($k in $cas) {
        $nom, $valeur, $ms, $exige = $k; Note "== $f : $nom"
        # Vidage demande par le programme.
        $t = Get-Date; [Faim]::Debut(); $null = [Faim]::Ecrire("$d\v", 30); [Pg]::Mettre([uint32]$valeur); [Pg]::Oter($ms); $v1 = [Faim]::Vider(); Start-Sleep 5; $v2 = [Faim]::Vider(); [Faim]::Fermer()
        Rebrancher; $r = [Faim]::Relire(); Note "   vidage : $v1 ; puis $v2 ; relus faux : $r ; annonces : $(Annonces $t)"
        if ($exige) { Voir "$f, vidage : rien de perdu" { $r } '0'; Voir "$f, vidage : reussi" { $v1 } '30 reussis, 0 refuses' }
        # Ecriture paresseuse : les fichiers sont fermes, personne ne demande rien.
        $t = Get-Date; [Faim]::Debut(); [Pg]::Mettre([uint32]$valeur); $null = [Faim]::Ecrire("$d\p", 30); [Faim]::Fermer(); [Pg]::Oter($ms + 6000); Start-Sleep ($ms / 1000 + 14)
        $avant = [Faim]::Relire(); Rebrancher; $r = [Faim]::Relire(); Note "   paresseuse : faux avant le debranchement : $avant ; relus faux : $r ; annonces : $(Annonces $t)"
        if ($exige) { Voir "$f, paresseuse : rien de perdu" { $r } '0' }
        # Projection en memoire.
        $t = Get-Date; $b = Octets 300000 77; [IO.File]::WriteAllBytes("$d\m", [byte[]]::new(300000)); Write-VolumeCache $l; $dit = 'sans erreur'
        $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile("$d\m", 'Open'); $w = $m.CreateViewAccessor(0, 300000); $w.WriteArray(0, $b, 0, 300000); [Pg]::Mettre([uint32]$valeur); [Pg]::Oter($ms)
        try { $w.Dispose() } catch { $dit = $_.Exception.InnerException.Message }; $m.Dispose(); Start-Sleep 8; Rebrancher
        $x = [IO.File]::ReadAllBytes("$d\m"); $faux = 0; for ($i = 0; $i -lt 300000; $i += 4096) { if ($x[$i] -ne $b[$i] -or $x[$i + 1] -ne $b[$i + 1]) { $faux++ } }
        Note "   projection : $dit ; pages fausses : $faux sur 74 ; annonces : $(Annonces $t)"
        if ($exige) { Voir "$f, projection : rien de perdu" { $faux } 0 }
    }
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$f : volume sain" { $script:code } 0
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

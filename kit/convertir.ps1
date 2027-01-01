# Chiffrer un volume APFS qui a deja un contenu, pendant qu'on s'en sert : fichiers ouverts, ecritures, verrouillage, debranchement en route, puis controle.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\fenetres.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs, uint drapeaux) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = drapeaux, Volume = vol, FileSystem = fs, Label = "Non", Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
Add-Type @'
using System; using System.IO; using System.Text; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Conv {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    public static int Lancer(string d, string mot, int volume = 1) {
        var m = Encoding.UTF8.GetBytes(mot); var b = new byte[104 + m.Length]; var g = new byte[96]; System.Security.Cryptography.RandomNumberGenerator.Create().GetBytes(g); int n;
        BitConverter.GetBytes(volume).CopyTo(b, 0); BitConverter.GetBytes(m.Length).CopyTo(b, 4); g.CopyTo(b, 8); m.CopyTo(b, 104);
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return DeviceIoControl(h, 0x9285C, b, b.Length, null, 0, out n, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error();
    }
    public static string Etat(string d) {       /* volume phase faits total erreur */
        var o = new byte[48]; int n; using (var h = CreateFile(d + "\\", 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero))
            return DeviceIoControl(h, 0x92860, null, 0, o, 48, out n, IntPtr.Zero) ? BitConverter.ToInt32(o, 0) + " " + BitConverter.ToInt32(o, 4) + " " + BitConverter.ToInt64(o, 8) + " " + BitConverter.ToInt64(o, 16) + " " + BitConverter.ToInt32(o, 24).ToString("X") : "erreur " + Marshal.GetLastWin32Error();
    }
    /* Combien de fois ces 32 octets, alignes sur 512, se trouvent-ils sur le disque ? */
    public static long Traces(string d, byte[] quoi) {
        long r = 0; var b = new byte[1 << 20]; int m;
        using (var h = CreateFile(@"\\.\" + d, 0x80000000u, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero))
            for (long at = 0; SetFilePointerEx(h, at, IntPtr.Zero, 0) && ReadFile(h, b, b.Length, out m, IntPtr.Zero) && m > 0; at += m)
                for (int s = 0; s + 512 <= m; s += 512) { int k = 0; while (k < 32 && b[s + k] == quoi[k]) k++; if (k == 32) r++; }
        return r;
    }
}
'@
[Cle]::Droit()
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"; $m = "Zz9-$([guid]::NewGuid())"
@('create vdisk file=C:\essai\p.vhdx maximum=1220 type=expandable', 'attach vdisk', 'create partition primary size=1200', 'assign letter=P') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
Voir 'formater' { [Fmt]::Faire($dll, '\??\P:', 'APFS', 1) } 0
$marque = [byte[]](1..32 | ForEach-Object { 200 + $_ % 50 }); $h = @{}
function Ecrire($f, $n, $graine) { $b = Octets $n $graine; for ($k = 0; $k -lt $n - 512; $k += 65536) { $marque.CopyTo($b, $k) }; [IO.File]::WriteAllBytes($f, $b); $h[$f] = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)) -replace '-', '' }
function Faux { "$($h.Count) $(@($h.Keys | Where-Object { (Hache $_) -ne $h[$_] }).Count)" }
0..4 | ForEach-Object { New-Item -ItemType Directory "P:\d$_" | Out-Null }
1..150 | ForEach-Object { Ecrire "P:\d$($_ % 5)\$_.bin" (20000 * $_) $_ }; 1..400 | ForEach-Object { Ecrire "P:\d$($_ % 5)\p$_.txt" (300 + $_) (1000 + $_) }
1..60 | ForEach-Object { $b = [byte[]]::new(9000 * $_); for ($j = 0; $j -lt $b.Length; $j += 97) { $b[$j] = $j / 97 % 251 }; $f = "P:\d$($_ % 5)\c$_.log"; [IO.File]::WriteAllBytes($f, $b); $h[$f] = Hache $f }
compact.exe /c /i /q P:\d0\c*.log P:\d1\c*.log P:\d2\c*.log P:\d3\c*.log P:\d4\c*.log | Out-Null
function Compresses { @(1..60 | Where-Object { ([IO.File]::GetAttributes("P:\d$($_ % 5)\c$_.log")) -band 2048 }).Count }
Voir 'fichiers compresses avant' { Compresses } 60; $z = [IO.File]::Open('P:\d4\c59.log', 'Open', 'Read', 'ReadWrite'); $null = $z.ReadByte()
Ecrire 'P:\efface.bin' 8000000 7; $h.Remove('P:\efface.bin'); Remove-Item 'P:\efface.bin'; Write-VolumeCache P
Voir 'traces en clair avant' { [Conv]::Traces('P:', $marque) -gt 1000 }
Voir 'mot de passe vide refuse' { [Conv]::Lancer('P:', '') } 87
$x = [IO.File]::Open('P:\d1\ouvert.bin', 'Create', 'ReadWrite', 'ReadWrite'); $x.Write((Octets 3000000 90), 0, 3000000); $x.Flush($true)
$y = [IO.File]::Open('P:\d0\150.bin', 'Open', 'Read', 'ReadWrite'); $null = $y.ReadByte()
$carte = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile('P:\d2\carte.bin', 'Create', [NullString]::Value, 4000000); $a = $carte.CreateViewAccessor()
Voir 'lancer le chiffrement' { [Conv]::Lancer('P:', $m) } 0; Voir 'en cours' { [Conv]::Etat('P:') -match '^1 ' }; Voir 'un second refuse' { [Conv]::Lancer('P:', $m) -ne 0 }
$t = [Diagnostics.Stopwatch]::StartNew(); $k = 0
while ($k -lt 12) { $k++
    0..970 | ForEach-Object { $a.Write($_ * 4096, [int]($_ + $k)) }
    $x.Position = 100000 * $k; $x.Write((Octets 70000 (500 + $k)), 0, 70000); if ($k % 3 -eq 0) { $x.Flush($true) }
    Ecrire "P:\d3\pendant$k.bin" (150000 * $k) (2000 + $k); Remove-Item "P:\d$($k % 5)\$k.bin"; $h.Remove("P:\d$($k % 5)\$k.bin")
    Rename-Item "P:\d$($k % 5)\$($k + 20).bin" "r$k.bin"; $h["P:\d$($k % 5)\r$k.bin"] = $h["P:\d$($k % 5)\$($k + 20).bin"]; $h.Remove("P:\d$($k % 5)\$($k + 20).bin")
    $f = "P:\d$($k % 5)\n$k.log"; [IO.File]::WriteAllBytes($f, [byte[]]::new(700000 * $k)); compact.exe /c /q $f | Out-Null; $h[$f] = Hache $f      # compression pendant le chiffrement
    $f = "P:\d$($k % 5)\c$k.log"; compact.exe /u /q $f | Out-Null
    if ($k -in 3, 8) { Note "   $([Conv]::Etat('P:'))" }
}
Voir 'lu pendant le chiffrement' { (Faux) -replace '^\d+ ' } 0; Note "   $([Conv]::Etat('P:'))"
$x.Position = 0; $lu = [byte[]]::new(3000000); $null = $x.Read($lu, 0, 3000000); $x.Close(); $y.Close(); $z.Position = 0; $lu2 = [byte[]]::new($z.Length); $null = $z.Read($lu2, 0, $lu2.Length); $z.Close()
Voir 'fichier compresse reste ouvert' { ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($lu2)) -replace '-', '') -eq $h['P:\d4\c59.log'] }
 $a.Flush(); $a.Dispose(); $carte.Dispose()
$h['P:\d1\ouvert.bin'] = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($lu)) -replace '-', ''; $h['P:\d2\carte.bin'] = Hache 'P:\d2\carte.bin'
Voir 'fichier projete en memoire' { $b = [IO.File]::ReadAllBytes('P:\d2\carte.bin'); @(0..970 | Where-Object { [BitConverter]::ToInt32($b, $_ * 4096) -ne $_ + 12 }).Count } 0
function Etape { Note "   $([Conv]::Etat('P:'))" }
foreach ($tour in 1..4) {      # debranche en route, plusieurs fois
    Etape; Write-VolumeCache P; Disque 'p' 'detach vdisk' | Out-Null; Disque 'p' 'attach vdisk' | Out-Null; Start-Sleep 2
    Voir "debranche $tour : verrouille" { [Cle]::Etat('P:') } '1 0'
    Voir "debranche $tour : ouvert par le mot de passe" { [Cle]::Ouvrir('P:\', $m) } 'fait'; Voir "debranche $tour : contenu" { (Faux) -replace '^\d+ ' } 0
}
Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir 'sain en route' { $script:code } 0
for ($i = 0; $i -lt 180 -and [Conv]::Etat('P:') -notmatch '^0 '; $i++) { if ($i % 20 -eq 0) { Etape }; Start-Sleep 1 }
Voir 'toujours compresses' { Compresses } 48; Voir 'fini' { [Conv]::Etat('P:') -match '^0 ' }; Voir 'contenu' { (Faux) -replace '^\d+ ' } 0; Write-VolumeCache P
Voir 'plus aucune trace en clair, fichier supprime compris' { [Conv]::Traces('P:', $marque) } 0
Lancer "$Kit\apfshfs-disk.exe" 'P: /C'; Voir 'sain a la fin' { $script:code } 0
Disque 'p' 'detach vdisk' | Out-Null; Disque 'p' 'attach vdisk' | Out-Null; Start-Sleep 2
Voir 'verrouille apres rebranchement' { [Cle]::Etat('P:') } '1 0'; Voir 'mauvais mot de passe' { [Cle]::Ouvrir('P:\', 'non') -ne 'fait' }; Voir 'ouvert' { [Cle]::Ouvrir('P:\', $m) } 'fait'; Voir 'contenu relu' { (Faux) -replace '^\d+ ' } 0
Disque 'p' 'detach vdisk' | Out-Null

Note '== disque presque plein'
@('create vdisk file=C:\essai\q.vhdx maximum=320 type=expandable', 'attach vdisk', 'create partition primary size=300', 'assign letter=Q') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1; Voir 'formater' { [Fmt]::Faire($dll, '\??\Q:', 'APFS', 1) } 0; $h = @{}
$g = 5000; foreach ($taille in 9000000, 400000, 4096) { while ($true) { $g++; $f = "Q:\$g.bin"; try { Ecrire $f $taille $g } catch { $h.Remove($f); Remove-Item $f -Force -ErrorAction SilentlyContinue; break } } }
Write-VolumeCache Q; Note "   $($h.Count) fichiers, $((Get-PSDrive Q).Free) octets libres"
$c = [Conv]::Lancer('Q:', $m); Note "   depart : $c, $([Conv]::Etat('Q:'))"
Voir 'accepte, ou refuse faute de place' { $c -in 0, 112 }
for ($i = 0; $i -lt 60 -and [Conv]::Etat('Q:') -notmatch '^0 |C000007F'; $i++) { Start-Sleep 1 }; Note "   $([Conv]::Etat('Q:'))"
Voir 'contenu, faute de place' { (Faux) -replace '^\d+ ' } 0
Disque 'q' 'detach vdisk' | Out-Null; Disque 'q' 'attach vdisk' | Out-Null; Start-Sleep 2; if ($c -eq 0) { Voir 'ouvert' { [Cle]::Ouvrir('Q:\', $m) } 'fait' }
Voir 'contenu apres debranchement' { (Faux) -replace '^\d+ ' } 0
foreach ($f in @($h.Keys | Sort-Object | Select-Object -First 4)) { Voir "supprimer $f" { [IO.File]::Delete($f); Test-Path $f } $false; $h.Remove($f) }; Write-VolumeCache Q
if ($c) { Voir 'lancer, avec de la place' { [Conv]::Lancer('Q:', $m) } 0 }
for ($i = 0; $i -lt 120 -and [Conv]::Etat('Q:') -notmatch '^0 '; $i++) { Start-Sleep 1 }
Voir 'fini' { [Conv]::Etat('Q:') -match '^0 ' }; Voir 'contenu a la fin' { (Faux) -replace '^\d+ ' } 0; Write-VolumeCache Q
Lancer "$Kit\apfshfs-disk.exe" 'Q: /C'; Voir 'sain' { $script:code } 0; Voir 'aucune trace en clair' { [Conv]::Traces('Q:', $marque) } 0
Disque 'q' 'detach vdisk' | Out-Null

$mdp = 'essai-seulement'
Note '== clic droit, Chiffrer'
@('create vdisk file=C:\essai\m.vhdx maximum=420 type=expandable', 'attach vdisk', 'create partition primary size=400', 'assign letter=M') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1; [Fmt]::Faire($dll, '\??\M:', 'APFS', 1) | Out-Null;
$h = @{}; 1..30 | ForEach-Object { Ecrire "M:\$_.bin" 9000000 (9000 + $_) }; $sh = New-Object -ComObject Shell.Application
function Clics($d) { @($sh.Namespace(17).ParseName("$d\").Verbs() | ForEach-Object { $_.Name -replace '&', '' } | Where-Object { $_ -match '^(Lock|Unlock\.\.\.|Encrypt)' }) -join ',' }
Voir 'M: chiffrer seulement' { Clics 'M:' } 'Encrypt...'; Voir 'C: aucune entree' { Clics 'C:' } ''
$v = $sh.Namespace(17).ParseName('M:\').Verbs() | Where-Object { ($_.Name -replace '&', '') -match '^Encrypt' } | Select-Object -First 1; if ($v) { $v.DoIt() }
Note "   $(Saisir $mdp 'chiffrer1')"; Note "   $(Saisir 'different' 'chiffrer2')"; Voir 'pas encore commence' { [Conv]::Etat('M:') -match '^0 ' }
$t2 = Saisir $mdp 'chiffrer3'; Note "   $t2"; Voir 'la fenetre dit que les saisies different' { $t2 -match 'different' }; Note "   $(Saisir $mdp 'chiffrer4')"
Start-Sleep 1; Photo 'chiffrer5'; Note "   $([Conv]::Etat('M:')), menu : $(Clics 'M:')"
Lancer "$Kit\apfshfs-disk.exe" 'M: /ENCRYPT'; Voir 'avancement par la commande' { $script:code } 0
for ($k = 0; $k -lt 90 -and [Conv]::Etat('M:') -notmatch '^0 '; $k++) { Start-Sleep 1 }; Start-Sleep 2; Photo 'chiffrer6'
Voir 'fini' { "$([Conv]::Etat('M:') -match '^0 ') $([Cle]::Etat('M:')) $(Clics 'M:')" } 'True 0 1 Lock'; Voir 'contenu' { (Faux) -replace '^\d+ ' } 0
Get-Process apfshfs-disk -ErrorAction SilentlyContinue | Stop-Process
Voir 'verrouiller' { for ($i = 0; $i -lt 10; $i++) { $r = [Cle]::Fermer('M:'); if ($r -ne 'erreur 5') { break }; Start-Sleep -Milliseconds 300 }; $r } 'fait'
Voir 'mot de passe tape dans la fenetre' { [Cle]::Ouvrir('M:\', $mdp) } 'fait'; Voir 'contenu relu' { (Faux) -replace '^\d+ ' } 0; Disque 'm' 'detach vdisk' | Out-Null

if (Test-Path "$Kit\deux.tgz") {      # deux.vhdx : volumes x et Dossier secret, en clair ; deux.txt : leur contenu
    Note '== disque a deux volumes'
    tar -xf "$Kit\deux.tgz" -C C:\essai; $n = @(Get-Content C:\essai\deux.txt -Encoding UTF8).Count
    Disque deux 'attach vdisk', 'rescan', 'select partition 2', 'assign letter=R noerr' | Out-Null; Disque deux 'select partition 1', 'assign letter=R noerr' | Out-Null; Start-Sleep 2
    Voir 'contenu' { [Cle]::Liste('R:', 'C:\essai\deux.txt', './') } "$n 0"
    Lancer "$Kit\apfshfs-disk.exe" 'R: /ENCRYPT'; Voir 'sans dire lequel : la liste, rien de fait' { "$script:code $($script:sortie -match '1\. .*\s+2\. ') $([Conv]::Etat('R:') -match '^0 ')" } '3 True True'
    Lancer "$Kit\apfshfs-disk.exe" 'R:\Autre /ENCRYPT'; Voir 'nom inconnu : la liste, rien de fait' { "$script:code $([Conv]::Etat('R:') -match '^0 ')" } '3 True'
    Voir 'demande sans volume refusee' { [Conv]::Lancer("R:", "x", 0) -ne 0 }
    Voir 'entree du clic droit' { Clics 'R:' } 'Encrypt...'
    function Un($nom, $mot) {
        $p = Start-Process "$Kit\apfshfs-disk.exe" "`"R:\$nom`" /ENCRYPT" -PassThru -NoNewWindow -RedirectStandardOutput C:\essai\s.txt; $null = $p.Handle; Note "   $(Saisir $mot), $(Saisir $mot)"
        if (-not $p.WaitForExit(60000)) { Photo 'bloque'; $p.Kill(); return 'trop long' }; Note "   $((Get-Content C:\essai\s.txt -Raw) -replace "`0", '' -replace '\s+', ' ')"; $p.ExitCode
    }
    function Finir { for ($k = 0; $k -lt 90 -and [Conv]::Etat('R:') -notmatch '^0 '; $k++) { Start-Sleep 1 }; [Conv]::Etat('R:') -match '^0 ' }
    function Brancher { Disque deux 'detach vdisk' | Out-Null; Start-Sleep 1; Disque deux 'attach vdisk' | Out-Null; Start-Sleep 3 }
    Voir 'chiffrer Secret' { Un 'Dossier secret' $mdp } 0; Voir 'Secret fini' { Finir }; Voir 'contenu des deux' { [Cle]::Liste('R:', 'C:\essai\deux.txt', './') } "$n 0"
    Brancher; Voir 'Secret verrouille, x non' { "$(Lister 'R:\Dossier secret') $((Lister 'R:\x') -match '^\d+$')" } 'erreur 6002 True'
    Voir 'chiffrer x a cote' { Un 'x' 'un-autre' } 0; Voir 'x fini' { Finir }
    Voir 'mot de passe de Secret' { [Cle]::Ouvrir('R:\Dossier secret', $mdp) } 'fait'; Voir 'contenu des deux' { [Cle]::Liste('R:', 'C:\essai\deux.txt', './') } "$n 0"
    Brancher; Voir 'verrouilles tous les deux' { "$(Lister 'R:\Dossier secret') $(Lister 'R:\x')" } 'erreur 6002 erreur 6002'
    Voir 'un mot de passe n''ouvre que son volume' { "$([Cle]::Ouvrir('R:\', $mdp)) $((Lister 'R:\Dossier secret') -match '^\d+$') $(Lister 'R:\x')" } 'fait True erreur 6002'
    Voir 'puis l''autre' { [Cle]::Ouvrir('R:\', 'un-autre') } 'fait'
    Voir 'contenu relu' { [Cle]::Liste('R:', 'C:\essai\deux.txt', './') } "$n 0"; Voir 'plus rien a chiffrer' { Clics 'R:' } 'Lock'
    Lancer "$Kit\apfshfs-disk.exe" 'R: /C'; Voir 'sain' { $script:code } 0; Disque deux 'detach vdisk' | Out-Null
}

Note '== disques pour macOS : fini, et arrete en route'
foreach ($i in 1, 2) {
    @("create vdisk file=C:\essai\mac$i.vhdx maximum=62 type=expandable", 'attach vdisk', 'create partition primary size=60', 'assign letter=T') | Set-Content C:\essai\d.txt -Encoding ascii
    diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1; [Fmt]::Faire($dll, '\??\T:', 'APFS', 1) | Out-Null; New-Item -ItemType Directory 'T:\d' | Out-Null
    foreach ($t in 0, 1, 4096, 70000, 1000000, 3000001) { [IO.File]::WriteAllBytes("T:\d\$t.bin", (Octets $t ($t + 1))) }
    foreach ($t in 3000, 200000, 5000000) { [IO.File]::WriteAllBytes("T:\d\z$t.log", [byte[]]::new($t)); compact.exe /c /q "T:\d\z$t.log" | Out-Null }
    Get-ChildItem 'T:\d' -File | Sort-Object Name | ForEach-Object { "$((Hache $_.FullName).ToLower())  ./d/$($_.Name)" } | Set-Content "C:\essai\mac$i.txt" -Encoding ascii
    Write-VolumeCache T; Voir "mac$i lance" { [Conv]::Lancer('T:', $mdp) } 0
    if ($i -eq 1) { for ($k = 0; $k -lt 60 -and [Conv]::Etat('T:') -notmatch '^0 '; $k++) { Start-Sleep 1 }; Voir 'mac1 fini' { [Conv]::Etat('T:') -match '^0 ' }; Lancer "$Kit\apfshfs-disk.exe" 'T: /C'; Voir 'mac1 sain' { $script:code } 0 } else { Note "   $([Conv]::Etat('T:'))" }
    Disque "mac$i" 'detach vdisk' | Out-Null
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Set-Location C:\essai; tar -czf retour.tgz mac1.vhdx mac2.vhdx mac1.txt mac2.txt $(if (Test-Path deux.vhdx) { 'deux.vhdx' }) $(Get-ChildItem *.png | ForEach-Object Name)
'<<<DISQUE'; [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\essai\retour.tgz'), 'InsertLineBreaks'); 'DISQUE>>>'
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

# Essai complet du pilote (mise en place, formatage, reparation, retrait) sur une machine virtuelle : GitHub, ou Windows 10 et 11.
# Ecrit pour Windows PowerShell 5.1. Refuse de partir sur un vrai PC.
param([string]$Kit)
$pc = Get-CimInstance Win32_ComputerSystem
if ("$($pc.Manufacturer) $($pc.Model)" -notmatch 'Virtual|VMware|QEMU|BOCHS|KVM|innotek|Parallels|Xen') { "A lancer uniquement dans une machine virtuelle ($($pc.Manufacturer) $($pc.Model))."; exit 1 }
$ErrorActionPreference = 'Continue'
$utf8 = New-Object Text.UTF8Encoding($false); [Console]::OutputEncoding = $utf8
$script:rate = 0
$montre = [Diagnostics.Stopwatch]::StartNew(); $debut = Get-Date
function Note($m) { [Console]::WriteLine("$([int]$montre.Elapsed.TotalSeconds)s $m") }
function Voir($quoi, [scriptblock]$b, $attendu = $true) {
    try { $r = & $b } catch { $r = "exception : $($_.Exception.Message)" }
    if ("$r" -eq "$attendu") { Note "OK    $quoi" } else { $script:rate++; Note "ECHEC $quoi : '$r' au lieu de '$attendu'" }
}
function Disque($quoi) {
    @("select vdisk file=`"C:\essai\disque.vhdx`"") + $quoi | Set-Content C:\essai\d.txt -Encoding ascii
    diskpart /s C:\essai\d.txt | Out-String
}
function Brancher {
    $r = Disque @('attach vdisk', 'rescan', 'select partition 1', 'assign letter=P noerr', 'select partition 2', 'assign letter=Q noerr',
        'select partition 3', 'assign letter=R noerr', 'list volume')
    Start-Sleep 1; $r
}
# Parties deja reussies avec ce driver, a ne pas refaire (SANS dans lancer.sh) : formatage, fenetre.
$sans = @(if (Test-Path "$Kit\sans.txt") { (Get-Content "$Kit\sans.txt") -split '\s+' })
function Hache($f) { (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash }
function Empreinte($b) { [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([byte[]]$b)) -replace '-', '' }
function Octets($n, $graine) { $b = [byte[]]::new($n); for ($i = 0; $i -lt $n; $i += 97) { $b[$i] = ($i * $graine + $graine) % 251 }; , $b }

New-Item -ItemType Directory C:\essai | Out-Null
$w = Get-CimInstance Win32_OperatingSystem; Note "$($w.Caption) $($w.Version)"
tar -xf "$Kit\disque.tgz" -C C:\essai
. "$Kit\poser.ps1"
. Poser
$prog = "$env:ProgramFiles\ApfsHfs"; $cleVF = 'HKLM:\SOFTWARE\VolFormat\FileSystems'; $nosFormats = 'APFS', 'APFS case-sensitive', 'HFS', 'HFS+', 'HFS+ journaled', 'HFSX', 'HFSX journaled'
Voir 'fichiers installes' { ((Get-ChildItem $prog).Name | Sort-Object) -join ' ' } (('apfshfs-disk.exe apfshfs-format.dll apfshfs-menu.dll enregistrer.cmd LICENSE NOTICE.txt optimisation.ps1' -split ' ' | Sort-Object) -join ' ')
Voir 'DLL de reparation dans System32' { ('uapfs', 'uhfs+', 'uhfs' | ForEach-Object { Test-Path "C:\Windows\System32\$_.dll" }) -join ' ' } 'True True True'
Voir 'aucun nom d editeur' { (Get-ChildItem $prog -Recurse).VersionInfo.CompanyName -join '' } ''
Voir 'formats ajoutes a VolFormat' { (Get-ChildItem $cleVF).PSChildName -join ',' } ($nosFormats -join ',')
Voir 'demarrage avec Windows' { (Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd).Start } 1
Voir 'optimisation programmee' { (Get-ScheduledTask -TaskPath '\APFS-HFS+\' -TaskName Optimisation).Actions.Execute } "$prog\apfshfs-disk.exe"
New-Item HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -Force | Out-Null
Brancher | Out-Null
$somme = @{}
Add-Type @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Lien {
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, int s, IntPtr p, int d, uint f, IntPtr t);
    [DllImport("kernel32")] static extern bool GetFileInformationByHandle(SafeFileHandle h, [Out] uint[] i);
    public static string Nombre(string f) { using (var h = CreateFile(f, 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) { var i = new uint[13]; return GetFileInformationByHandle(h, i) ? i[10].ToString() : "erreur " + Marshal.GetLastWin32Error(); } }
}
'@
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Trim {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint c, IntPtr i, int il, long[] o, int ol, out int n, IntPtr v);
    /* Verrouille puis deverrouille sans demonter, comme chkdsk en lecture seule. */
    public static string Verrou(string d) {
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            var o = new long[2]; int n;
            for (int i = 0; !DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, o, 16, out n, IntPtr.Zero); i++) {
                if (i == 40) return "refuse " + Marshal.GetLastWin32Error();
                System.Threading.Thread.Sleep(250);
            }
            return DeviceIoControl(h, 0x9001C, IntPtr.Zero, 0, o, 16, out n, IntPtr.Zero) ? "fait" : "erreur " + Marshal.GetLastWin32Error();
        }
    }
    /* Ce que Windows demande pour savoir si un volume est a reparer (FSCTL_IS_VOLUME_DIRTY) : 1, ou 0. */
    public static string Sale(string d) {
        using (var h = CreateFile(@"\\.\" + d, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            var o = new long[2]; int n;
            return DeviceIoControl(h, 0x90078, IntPtr.Zero, 0, o, 4, out n, IntPtr.Zero) ? (o[0] & 1).ToString() : "erreur " + Marshal.GetLastWin32Error();
        }
    }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Rappel(IntPtr n, IntPtr c, int action, IntPtr data, int taille);
    [DllImport("cfgmgr32")] static extern int CM_Register_Notification(byte[] filtre, IntPtr c, Rappel r, out IntPtr n);
    [DllImport("cfgmgr32")] static extern int CM_Unregister_Notification(IntPtr n);
    /* L'evenement GUID_IO_VOLUME_NEED_CHKDSK arrive-t-il aux programmes quand ce volume est parcouru ? */
    public static string Alerte(string d) {
        var voulu = new Guid("799a0960-0a0b-4e03-ad88-2fa7c6ce748a"); int recus = 0; IntPtr n;
        Rappel r = (a, b, action, data, taille) => {
            if (action == 6 && (Guid)Marshal.PtrToStructure(new IntPtr(data.ToInt64() + 8), typeof(Guid)) == voulu) System.Threading.Interlocked.Increment(ref recus);
            return 0;
        };
        using (var h = CreateFile(@"\\.\" + d, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            var f = new byte[416]; f[0] = 0xA0; f[1] = 1; f[8] = 1;     /* CM_NOTIFY_FILTER, DEVICEHANDLE */
            BitConverter.GetBytes(h.DangerousGetHandle().ToInt64()).CopyTo(f, 16);
            int e = CM_Register_Notification(f, IntPtr.Zero, r, out n);
            if (e != 0) return "inscription refusee " + e;
            for (int i = 0; i < 3; i++) { try { System.IO.Directory.GetFileSystemEntries(d + "\\", "*", System.IO.SearchOption.AllDirectories); } catch (Exception) { } }
            System.Threading.Thread.Sleep(1000);
            CM_Unregister_Notification(n); GC.KeepAlive(r);
        }
        return recus.ToString();
    }
    public static string Tout(string d) {
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            var o = new long[2]; int n;
            return DeviceIoControl(h, 0x9A840, IntPtr.Zero, 0, o, 16, out n, IntPtr.Zero) ? o[0] + " " + o[1] : "erreur " + Marshal.GetLastWin32Error();
        }
    }
}
'@
foreach ($v in @(@('P:', 'APFS', 'Pomme'), @('Q:', 'HFS+', 'Journal'), @('R:', 'HFS', 'Ancien'))) {
    $d, $fs, $nom = $v; $liens = $fs -ne 'HFS'
    Note "== $fs sur $d"
    $i = [IO.DriveInfo]::new($d)
    Voir "$fs monte" { "$($i.DriveFormat) $($i.VolumeLabel)" } "$fs $nom"
    if (-not $i.IsReady) { continue }
    Note "   libre : $($i.AvailableFreeSpace) sur $($i.TotalSize)"
    if ($liens) {
        Voir 'fichier du disque lu' { Get-Content "$d\dossier\fichier.txt" -Raw } 'contenu du fichier'
        Voir 'lien de fichier suivi' { Get-Content "$d\vers-fichier" -Raw } 'contenu du fichier'
        Voir 'lien de dossier suivi' { Get-Content "$d\vers-dossier\fichier.txt" -Raw } 'contenu du fichier'
        Voir 'lien vers le haut suivi' { Get-Content "$d\vers-dossier\remonte" -Raw } 'a la racine'
        Voir 'lien absolu suivi' { Get-Content "$d\dossier\absolu\fichier.txt" -Raw } 'contenu du fichier'
        Voir 'jonction vers C: suivie' { Test-Path "$d\jonction\System32\ntoskrnl.exe" }
        Voir 'lien vers C: suivi' { (Hache "$d\ailleurs") -eq (Hache C:\Windows\win.ini) }
        cmd /c dir /a "$d\"
    }
    Voir 'alias du Finder, fichier' { "$(Get-Content "$d\alias\signet" -Raw) $((Get-Item "$d\alias\signet" -Force).LinkType)" } 'vu par un alias SymbolicLink'
    Voir 'alias du Finder, dossier' { Get-Content "$d\Alias du dossier\cible.txt" -Raw } 'vu par un alias'
    Voir 'alias du Finder, cible deplacee' { Get-Content "$d\alias\signet-bouge" -Raw } 'deplace'
    if ($fs -ne 'APFS') { Voir 'alias ancien' { "$(Get-Content "$d\alias\ancien2" -Raw)|$(Get-Content "$d\alias\ancien-dossier3\cible.txt" -Raw)" } 'vu par un alias|vu par un alias' }
    Voir 'alias vers un autre volume : fichier ordinaire' { $x = Get-Item "$d\alias\ailleurs"; "$($x.LinkType)|$($x.Length -gt 200)" } '|True'
    $a = "$d\alias\ailleurs"; $somme[$a] = Hache $a
    Voir 'alias non transforme' { fsutil reparsepoint delete "$d\alias\signet" | Out-Null; "$($LASTEXITCODE -ne 0) $(Get-Content "$d\alias\signet" -Raw)" } 'True vu par un alias'
    Voir 'ecriture a travers un alias' { [IO.File]::WriteAllText("$d\alias\signet", 'change'); [IO.File]::ReadAllText("$d\alias\Sous Dossier\cible.txt") } 'change'
    [IO.File]::WriteAllText("$d\alias\Sous Dossier\cible.txt", 'vu par un alias')
    Voir 'alias renomme puis supprime, cible gardee' { Rename-Item "$d\alias\demarrage" 'alias 2'; $x = Get-Content "$d\alias\alias 2" -Raw; Remove-Item "$d\alias\alias 2"; "$x $(Test-Path "$d\alias\alias 2") $(Test-Path "$d\alias\Sous Dossier\cible.txt")" } 'vu par un alias False True'
    if ($liens) {
        $faux = @(); $vus = 0
        foreach ($l in Get-Content "$d\compresse\sommes.txt") {
            $h, $n, $nom = $l -split ' '; if ($nom -in '3-page', '4-melange') { continue }      # supprimes en fabriquant l'image
            $f = "$d\compresse\$nom"; $vus++
            try { if ((Get-Item $f).Length -ne $n -or (Hache $f) -ne $h) { $faux += $nom } } catch { $faux += "$nom $($_.Exception.Message)" }
            $somme[$f] = $h
        }
        Voir 'fichiers compresses par macOS lus' { "$($vus -gt 20) $($faux -join ', ')" } 'True '
        $f = "$d\compresse\4-grand"
        Voir 'fichier compresse lu au milieu et projete' {
            $x = [IO.File]::ReadAllBytes($f); $s = [IO.File]::OpenRead($f); $s.Position = 65000; $b = [byte[]]::new(2000); $null = $s.Read($b, 0, 2000); $s.Close()
            $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile($f, 'Open', [NullString]::Value, 0, 'Read'); $a = $m.CreateViewAccessor(0, 0, 'Read'); $q = [byte[]]::new(2000); $null = $a.ReadArray(65000, $q, 0, 2000); $a.Dispose(); $m.Dispose()
            "$((Empreinte $b) -eq (Empreinte $x[65000..66999])) $((Empreinte $q) -eq (Empreinte $b))" } 'True True'
        Voir 'fichier compresse copie' { Copy-Item $f "$d\compresse\copie"; (Hache "$d\compresse\copie") -eq (Hache $f) }
        [IO.File]::AppendAllText("$d\compresse\copie", 'x'); $somme["$d\compresse\copie"] = Hache "$d\compresse\copie"
        # Ouvert en ecriture, un fichier compresse redevient ordinaire, comme sur un Mac.
        $date = (Get-Item $f).LastWriteTime; $avant = Hache $f
        [IO.File]::Open($f, 'Open', 'ReadWrite', 'ReadWrite').Close()
        Voir 'fichier compresse ouvert en ecriture, sans changement' { "$((Hache $f) -eq $avant) $((Get-Item $f).LastWriteTime -eq $date)" } 'True True'
        $x = [IO.File]::ReadAllBytes($f); [IO.File]::AppendAllText($f, 'x')
        Voir 'fichier compresse allonge' { (Empreinte ([IO.File]::ReadAllBytes($f))) -eq (Empreinte ($x + [byte]120)) }
        $somme[$f] = Hache $f
        $f = "$d\compresse\12-grand"; $x = [IO.File]::ReadAllBytes($f)
        $lu = [IO.File]::Open($f, 'Open', 'Read', 'ReadWrite'); $null = $lu.ReadByte()          # un lecteur garde le fichier ouvert
        $s = [IO.File]::Open($f, 'Open', 'ReadWrite', 'ReadWrite'); $s.Position = 70000; $s.Write([byte[]](1, 2, 3), 0, 3); $s.Close()
        $x[70000] = 1; $x[70001] = 2; $x[70002] = 3
        $lu.Position = 0; $tout = [byte[]]::new($x.Length); $n = 0; while ($n -lt $tout.Length) { $q = $lu.Read($tout, $n, $tout.Length - $n); if (-not $q) { break }; $n += $q }; $lu.Close()
        Voir 'fichier compresse modifie pendant une lecture' { "$((Empreinte $tout) -eq (Empreinte $x)) $((Empreinte ([IO.File]::ReadAllBytes($f))) -eq (Empreinte $x))" } 'True True'
        $somme[$f] = Hache $f
        $f = "$d\compresse\8-grand"
        Voir 'fichier compresse remplace' { [IO.File]::WriteAllText($f, 'neuf'); [IO.File]::ReadAllText($f) } 'neuf'
        $somme[$f] = Hache $f
    }
    New-Item -ItemType Directory "$d\essai" | Out-Null
    $k = 0
    foreach ($n in 0, 1, 511, 4096, 4097, 70000, 1048576, 3000001) {
        $k++; $f = "$d\essai\f$n.bin"; $b = Octets $n (3 + $k)
        [IO.File]::WriteAllBytes($f, $b)
        [IO.File]::WriteAllBytes('C:\essai\ref.bin', $b)
        Voir "ecriture de $n octets" { (Hache $f) -eq (Hache C:\essai\ref.bin) }
        $somme[$f] = Hache C:\essai\ref.bin
    }
    $f = "$d\essai\ajout.txt"
    'debut' | Set-Content $f; 1..500 | ForEach-Object { "ligne $_" } | Add-Content $f
    Voir 'ajouts' { (Get-Content $f).Count } 501
    $s = [IO.File]::Open($f, 'Open', 'ReadWrite'); $s.SetLength(100); $s.SetLength(9000); $s.Position = 8000; $s.WriteByte(7); $s.Close()
    Voir 'taille changee, zeros entre les deux' { $b = [IO.File]::ReadAllBytes($f); "$($b.Length) $($b[99] -ne 0) $(($b[100..7999] | Measure-Object -Sum).Sum) $($b[8000])" } '9000 True 0 7'
    $somme[$f] = Hache $f
    $f = "$d\essai\projection.bin"
    $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile($f, 'Create', [NullString]::Value, 200000)
    $a = $m.CreateViewAccessor(); for ($j = 0; $j -lt 200000; $j += 1000) { $a.Write($j, [byte]($j / 1000 % 250 + 1)) }; $a.Flush(); $a.Dispose(); $m.Dispose()
    Voir 'ecriture par projection' { $b = [IO.File]::ReadAllBytes($f); $x = 0; for ($j = 0; $j -lt 200000; $j += 1000) { if ($b[$j] -eq ($j / 1000 % 250 + 1)) { $x++ } }; "$($b.Length) $x" } '200000 200'
    $somme[$f] = Hache $f
    Copy-Item C:\Windows\System32\drivers\etc "$d\essai\etc" -Recurse
    Voir 'copie d''un dossier' { (Get-ChildItem "$d\essai\etc").Count -eq (Get-ChildItem C:\Windows\System32\drivers\etc).Count }
    Rename-Item "$d\essai\etc" 'Été renommé'
    Voir 'dossier renomme' { Test-Path "$d\essai\Été renommé\hosts" }
    $somme["$d\essai\Été renommé\hosts"] = Hache C:\Windows\System32\drivers\etc\hosts
    Move-Item "$d\essai\Été renommé\services" "$d\essai\services"
    Voir 'fichier deplace' { (Hache "$d\essai\services") -eq (Hache C:\Windows\System32\drivers\etc\services) }
    Remove-Item "$d\essai\services"
    Voir 'fichier supprime' { Test-Path "$d\essai\services" } 'False'
    $q = Get-Item "$d\essai\f4096.bin"; $q.LastWriteTime = '2020-02-03 04:05:06'; $q.IsReadOnly = $true
    Voir 'date et lecture seule' { $q = Get-Item "$d\essai\f4096.bin"; "$($q.LastWriteTime.ToString('s')) $($q.IsReadOnly)" } '2020-02-03T04:05:06 True'
    $sh = New-Object -ComObject WScript.Shell; $l = $sh.CreateShortcut("$d\essai\raccourci.lnk"); $l.TargetPath = "$d\essai\f70000.bin"; $l.Save()
    Voir 'raccourci relu' { $sh.CreateShortcut("$d\essai\raccourci.lnk").TargetPath } "$d\essai\f70000.bin"
    if ($liens) {
        New-Item -ItemType Directory "$d\essai\cible" | Out-Null; 'garde' | Set-Content "$d\essai\cible\garde.txt"
        cmd /c "mklink $d\essai\lf cible\garde.txt & mklink /D $d\essai\ld cible & mklink $d\essai\abs $d\essai\cible\garde.txt"
        # mklink /J n'accepte que NTFS (controle fait par cmd.exe) ; les autres programmes creent des jonctions.
        New-Item -ItemType Junction "$d\essai\jl" -Target "$d\essai\cible" | Out-Null
        New-Item -ItemType Junction "$d\essai\jc" -Target C:\Windows | Out-Null
        foreach ($p in 'lf', 'abs', 'ld\garde.txt', 'jl\garde.txt') { Voir "lien cree, lu par $p" { Get-Content "$d\essai\$p" } 'garde' }
        Voir 'jonction creee vers C:' { Test-Path "$d\essai\jc\win.ini" }
        Voir 'nature des liens' { ('lf', 'ld', 'jc' | ForEach-Object { $x = Get-Item "$d\essai\$_" -Force; "$($x.LinkType):$($x.PSIsContainer)" }) -join ' ' } 'SymbolicLink:False SymbolicLink:True Junction:True'
        cmd /c dir /a "$d\essai"
        # Un dossier n'a qu'un nom, comme en NTFS, meme avec des sous-dossiers : sinon PowerShell y voit un lien physique.
        New-Item -ItemType Directory "$d\essai\nid\a", "$d\essai\nid\b" -Force | Out-Null
        Voir 'dossier : un seul lien' { ("$d\", "$d\essai", "$d\essai\nid" | ForEach-Object { "$([Lien]::Nombre($_))$((Get-Item -LiteralPath $_ -Force).LinkType)" }) -join ' ' } '1 1 1'
        Voir 'lien physique du disque lu' { Get-Content "$d\physique-2" -Raw } 'partage'
        # mklink /H est reserve a NTFS par cmd.exe lui-meme, comme /J.
        New-Item -ItemType HardLink "$d\essai\hl" -Value "$d\essai\cible\garde.txt" | Out-Null
        New-Item -ItemType HardLink "$d\essai\cible\h2" -Value "$d\essai\hl" | Out-Null
        'par h2' | Set-Content "$d\essai\cible\h2"
        Voir 'lien physique cree, contenu commun' { "$(Get-Content "$d\essai\hl") $(Get-Content "$d\essai\cible\garde.txt") $((Get-Item "$d\essai\hl").LinkType)" } 'par h2 par h2 HardLink'
        Remove-Item "$d\essai\cible\h2"
        Voir 'un nom supprime, les autres restent' { Get-Content "$d\essai\hl" } 'par h2'
        $somme["$d\essai\hl"] = Hache "$d\essai\hl"
        'par le lien' | Set-Content "$d\essai\lf"
        Voir 'ecriture a travers un lien' { Get-Content "$d\essai\cible\garde.txt" } 'par le lien'
        cmd /c "del $d\essai\lf & rmdir $d\essai\ld & rmdir $d\essai\jl & rmdir $d\essai\jc"
        Voir 'liens supprimes' { ('lf', 'ld', 'jl', 'jc' | Where-Object { Get-Item "$d\essai\$_" -Force -ErrorAction SilentlyContinue }).Count } 0
        $somme["$d\essai\hl"] = Hache "$d\essai\hl"
        Voir 'cibles intactes' { "$(Get-Content "$d\essai\cible\garde.txt") $(Test-Path C:\Windows\win.ini)" } 'par le lien True'
    }
    1..150 | ForEach-Object { [IO.File]::WriteAllText("$d\essai\cible$_.txt", "numero $_") }
    Voir '150 fichiers listes' { (Get-ChildItem "$d\essai" -Filter 'cible*.txt').Count } 150
    1..150 | Where-Object { $_ % 3 } | ForEach-Object { Remove-Item "$d\essai\cible$_.txt" }
    Voir '100 fichiers supprimes' { (Get-ChildItem "$d\essai" -Filter 'cible*.txt').Count } 50
    # Des petits fichiers ne doivent pas laisser de trous entre eux : a controler dans l'espace libre du disque rendu.
    New-Item -ItemType Directory "$d\essai\petits" | Out-Null
    1..60 | ForEach-Object { [IO.File]::WriteAllText("$d\essai\petits\$_.txt", "petit $_") }
    # L'ecriture reprend apres un verrouillage sans demontage.
    foreach ($t in 1, 2, 3) {
        Voir "volume verrouille puis libere ($t)" { [Trim]::Verrou($d) } 'fait'
        1..20 | ForEach-Object { [IO.File]::WriteAllText("$d\essai\verrou$t-$_.txt", "tour $t numero $_") }
        if ($t -gt 1) { Remove-Item "$d\essai\verrou$($t - 1)-1?.txt" }
    }
    Voir 'fichiers ecrits apres les verrouillages' { "$((Get-ChildItem "$d\essai" -Filter 'verrou*.txt').Count) $(Get-Content "$d\essai\verrou1-3.txt")" } '40 tour 1 numero 3'
    $somme["$d\essai\verrou3-17.txt"] = Hache "$d\essai\verrou3-17.txt"; $somme["$d\essai\verrou1-5.txt"] = Hache "$d\essai\verrou1-5.txt"
}
Note '== partitions de type Apple (GPT)'
function Apple { [IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady -and $_.VolumeLabel -in 'Interne1', 'Interne2' } | Sort-Object VolumeLabel | ForEach-Object { "$($_.VolumeLabel)=$($_.Name[0])" } }
function Lettres { $m = Get-Item HKLM:\SYSTEM\MountedDevices; foreach ($p in $m.Property) { $v = $m.GetValue($p); if ($v.Length -lt 60) { "   $p = $([BitConverter]::ToString($v) -replace '-', '')" } }; (mountvol) -match 'Volume\{|:\\|NO MOUNT' }
function Vdisk($n, $quoi) { @("select vdisk file=`"C:\essai\$n`"", $quoi) | Set-Content C:\essai\g.txt -Encoding ascii; diskpart /s C:\essai\g.txt > C:\essai\g.log }
Vdisk 'interne.vhdx' 'attach vdisk'; Start-Sleep 2
Start-Sleep 2
$l1 = (Apple) -join ' '
Get-Partition | Format-Table DiskNumber, PartitionNumber, DriveLetter, Type, GptType | Out-String
Voir 'lettres donnees aux partitions Apple' { $l1 -match 'Interne1=[D-Z] Interne2=[D-Z]' }
Note "   $l1"
Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -ErrorAction SilentlyContinue | Out-String
Lettres
Vdisk 'interne.vhdx' 'detach vdisk'; Start-Sleep 1; Vdisk 'interne.vhdx' 'attach vdisk'
for ($i = 0; $i -lt 8 -and @(Apple).Count -lt 2; $i++) { Start-Sleep 1 }
Voir 'memes lettres apres rebranchement' { (Apple) -join ' ' } $l1
Lettres
$une = ($l1 -split '[= ]')[1]
if ($une) {
    'interne' | Set-Content "${une}:\essai.txt"
    mountvol "${une}:" /D
    Vdisk 'interne.vhdx' 'detach vdisk'; Start-Sleep 1; Vdisk 'interne.vhdx' 'attach vdisk'; Start-Sleep 5
    $l2 = (Apple) -join ' '; Note "   apres retrait de ${une}: et rebranchement : $l2"
    Lettres
    Voir 'lettre retiree par l utilisateur non rendue, autre gardee' { $l2 } ($l1 -split ' ')[1]
}
Vdisk 'interne.vhdx' 'detach vdisk'
Note '== TRIM'
foreach ($d in 'P:', 'Q:', 'R:') {
    $x = [Trim]::Tout($d); $libre = ([IO.DriveInfo]$d).AvailableFreeSpace
    Note "   $d signale et accepte : $x (libre : $libre)"
    Voir "TRIM accepte sur $d" { $a, $b = $x -split ' '; [long]$a -ge 0.8 * $libre -and [long]$b -gt [long]$a }
}
function Lancer($exe, $arg) {
    $o = "C:\essai\sortie.txt"; '' | Set-Content C:\essai\vide.txt
    $p = Start-Process $exe $arg -NoNewWindow -PassThru -RedirectStandardOutput $o -RedirectStandardError "$o.err" -RedirectStandardInput C:\essai\vide.txt
    $null = $p.Handle
    if (-not $p.WaitForExit(20000)) { $p.Kill(); $code = 'trop long' } else { $code = $p.ExitCode }
    Note "--- $exe $arg : code $code"
    Get-Content $o, "$o.err" -ErrorAction SilentlyContinue | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ } | Select-Object -First 14 | ForEach-Object { "    $_" }
    $script:code = $code; $script:sortie = (Get-Content $o -Raw) -replace "`0", ''
}
Note '== verification'
foreach ($d in 'Q:', 'R:') { Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "verification de $d" { $script:code } 0; Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "reparation de $d, rien a faire" { $script:code } 0; Voir "$d remonte" { Test-Path "$d\essai" } }
Lancer "$Kit\apfshfs-disk.exe" "C: /F"; Voir 'C: refuse' { $script:code } 2
Lancer "$Kit\apfshfs-disk.exe" "D: /F"; Voir 'D: refuse' { $script:code -in 2, 3 }     # 3 : lecteur de CD vide
Note '== formatage par la bibliotheque donnee a VolFormat'
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    [DllImport("kernel32")] static extern bool FreeLibrary(IntPtr h);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Prog(IntPtr c, uint p);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate uint Fn(ref Req r);
    static Prog oui = (c, p) => 1;
    public static uint Faire(string dll, string vol, string fs, string nom, uint bloc) {
        var h = LoadLibrary(dll); var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(h, "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = nom, Block = bloc, Progress = Marshal.GetFunctionPointerForDelegate(oui) };
        r.Size = (uint)Marshal.SizeOf(r); uint e = f(ref r); FreeLibrary(h); return e;
    }
}
'@
@('create vdisk file=C:\essai\format.vhdx maximum=200 type=expandable', 'attach vdisk', 'create partition primary', 'assign letter=K') | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null
foreach ($n in $(if ('formatage' -notin $sans) { $nosFormats })) {
    $lib = (Get-ItemProperty "$cleVF\$n").Library
    Voir "formatage $n" { [Fmt]::Faire($lib, '\??\K:', $n, "Neuf $($n.Length)", 0) } 0
    $i = [IO.DriveInfo]::new('K:'); for ($t = 0; $t -lt 20 -and -not $i.IsReady; $t++) { Start-Sleep -Milliseconds 250 }
    Voir "$n monte, nom" { $i.VolumeLabel } "Neuf $($n.Length)"
    New-Item -ItemType Directory K:\d | Out-Null; 1..40 | ForEach-Object { [IO.File]::WriteAllBytes("K:\d\$_.bin", (Octets (3000 * $_) $_)) }
    Remove-Item K:\d\7.bin
    Lancer "$Kit\apfshfs-disk.exe" 'K: /C'; Voir "$n sain apres ecriture" { $script:code } 0
    Note "   $($i.DriveFormat), $($i.AvailableFreeSpace) libres, $(@(Get-ChildItem K:\d).Count) fichiers"
}
"select vdisk file=C:\essai\format.vhdx`ndetach vdisk" | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null
Add-Type -Namespace N -Name Dos -MemberDefinition '[DllImport("kernel32", CharSet = CharSet.Unicode)] public static extern int QueryDosDeviceW(string n, System.Text.StringBuilder b, int m);'
# Evenements 55 de ce volume dans le journal Systeme depuis $t, ecrits par le pilote.
function Evenements($d, $t) {
    $b = New-Object Text.StringBuilder 260; [N.Dos]::QueryDosDeviceW($d, $b, 260) | Out-Null; Start-Sleep 2
    $e = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 55; StartTime = $t } -ErrorAction SilentlyContinue | Where-Object { @($_.Properties | ForEach-Object { "$($_.Value)" }) -contains "$b" })
    $e | Select-Object -First 1 | ForEach-Object { Note "   $($_.ProviderName), niveau $($_.Level), $b : $($_.Message -replace '\s+', ' ')" }; $e.Count
}
function Ouvrir($d) { try { [IO.Directory]::GetFileSystemEntries("$d\").Count -gt 0 } catch { $e = $_.Exception; if ($e.InnerException) { $e = $e.InnerException }; "erreur $($e.HResult -band 0xffff)" } }
# Lettres des cinq volumes de alertes.vhdx : HFS+ illisible, HFS+ mal demonte, HFS+ coupe, HFS illisible, APFS illisible.
function Alertes($quoi) {
    tar -xf "$Kit\alertes.tgz" -C C:\essai
    @('select vdisk file="C:\essai\alertes.vhdx"', $quoi) | Set-Content C:\essai\g.txt -Encoding ascii; diskpart /s C:\essai\g.txt > C:\essai\g.log; Start-Sleep 4
    @(Get-Partition -DiskNumber (Get-DiskImage C:\essai\alertes.vhdx).Number | Sort-Object Offset | ForEach-Object { "$($_.DriveLetter):" })
}
$noms = 'HFS+ HFS+ HFS+ HFS APFS'         # GetVolumeInformation doit repondre, meme si la racine est illisible
Note '== volumes sains : rien a reparer'
foreach ($d in 'P:', 'Q:', 'R:') { Voir "$d, aucun evenement 55 depuis le debut" { Evenements $d $debut } '0' }
foreach ($d in 'P:', 'Q:', 'R:') { Voir "$d sain pour Windows" { [Trim]::Sale($d) } '0' }
Note '== reparation de volumes abimes'
tar -xf "$Kit\abime.tgz" -C C:\essai
$deja = [IO.DriveInfo]::GetDrives().Name; $t = Get-Date
"select vdisk file=C:\essai\abime.vhdx`nattach vdisk`nrescan" | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 4
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Chk {      // comme le module commun de VolFormat : la DLL inscrite, un chemin NT
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    [DllImport("kernel32")] static extern bool FreeLibrary(IntPtr h);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct DStr { public IntPtr T, R; public string S; }
    [StructLayout(LayoutKind.Sequential)] struct Opt { public byte Major, Minor; public uint Flags; }
    [UnmanagedFunctionPointer(CallingConvention.Winapi, SetLastError = true)] delegate int Fn(ref DStr v, IntPtr m, byte fix, ref Opt o, out uint code);
    public static string Faire(string dll, string vol, bool fix) {
        var h = LoadLibrary(dll); var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(h, "ChkdskEx"), typeof(Fn));
        var v = new DStr { S = vol }; var o = new Opt(); uint c; int r = f(ref v, IntPtr.Zero, (byte)(fix ? 1 : 0), ref o, out c);
        int e = Marshal.GetLastWin32Error(); FreeLibrary(h); return c + " " + (r != 0) + (r != 0 ? "" : " " + e);
    }
}
'@
function Dll($n) { (Get-ItemProperty "HKLM:\SOFTWARE\VolFormat\Checkers\$n").Library }
foreach ($x in @('P:', 'APFS'), @('Q:', 'HFS+'), @('R:', 'HFS'), @('C:', '')) {
    foreach ($n in 'APFS', 'HFS+', 'HFS') {
        Voir "chkdsk, DLL $n sur $($x[0])" { [Chk]::Faire((Dll $n), "\??\$($x[0])", $true) } $(if ($n -eq $x[1]) { '0 True' } else { '3 False 1005' })
    }
}
$abimes = @([IO.DriveInfo]::GetDrives().Name | Where-Object { $_ -notin $deja } | ForEach-Object { $_.Substring(0, 2) })
Voir 'lettres donnees aux volumes abimes' { $abimes.Count } 2
foreach ($d in $abimes) {
    $vu = [Trim]::Sale($d); $nb = [Trim]::Alerte($d); Note "   $d au montage : $vu, evenements recus : $nb"
    if ($vu -eq '0') { Voir "degat de $d vu en cours d usage : Windows prevenu une fois" { $nb } '1' }
    Voir "$d, un evenement 55 a son nom" { Evenements $d $t } '1'
    Note "   ouverture de $d : $(try { [IO.Directory]::GetFileSystemEntries("$d\").Count } catch { $_.Exception.InnerException.Message })"
    Note "   $d avant : $(@(Get-ChildItem "$d\" -Recurse -Force -ErrorAction SilentlyContinue).Count) elements"
    [GC]::Collect(); [GC]::WaitForPendingFinalizers()      # un dossier illisible laisse PowerShell le garder ouvert
    Voir "$d annonce a Windows comme a reparer" { [Trim]::Sale($d) } '1'
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "anomalies vues sur $d" { $script:code } 3
    $n = @{ APFS = 'APFS'; HFS = 'HFS+' }[([IO.DriveInfo]$d).DriveFormat.TrimEnd('+')]
    Voir "chkdsk, DLL $n sur $d abime, sans /f" { [Chk]::Faire((Dll $n), "\??\$d", $false) } '3 True'
    (Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace).PSObject.Properties | Where-Object Name -like 'verrou*' | ForEach-Object { Note "   $($_.Name) : $($_.Value -join ' ')" }
    if ($n -eq 'APFS') { Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "anomalies corrigees sur $d" { $script:code } 1 }
    else { Voir "chkdsk /f, DLL $n sur $d" { [Chk]::Faire((Dll $n), "\??\$d", $true) } '1 True' }
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d sans anomalie" { $script:code } 0
    $e = $null; $n = @(Get-ChildItem "$d\" -Recurse -Force -ErrorVariable e -ErrorAction SilentlyContinue).Count
    $e | Select-Object -First 5 | ForEach-Object { Note "   $($_.Exception.Message)" }; [GC]::Collect(); [GC]::WaitForPendingFinalizers()
    Note "   $d apres : $n elements"; Voir "$d relu en entier" { $n -gt 100 -and $e.Count -eq 0 }
    Voir "$d repare, plus rien a annoncer" { [Trim]::Sale($d) } '0'
    Voir "$d accepte l ecriture" { [IO.File]::WriteAllText("$d\apres.txt", 'ok'); Get-Content "$d\apres.txt" } 'ok'
    Voir "$d, pas d autre evenement 55 apres la reparation" { Evenements $d $t } '1'
}
Note '== fenetre de reparation de Windows'
Vdisk 'abime.vhdx' 'detach vdisk'; Start-Sleep 1
tar -xf "$Kit\abime.tgz" -C C:\essai
Vdisk 'abime.vhdx' 'attach vdisk'; Start-Sleep 4
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
Add-Type @'
using System; using System.Threading; using System.Runtime.InteropServices;
[ComImport, Guid("504b27aa-001f-4179-9ad0-663a37c317a9"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IRepare { [PreserveSig] int Show(IntPtr w, [MarshalAs(UnmanagedType.LPWStr)] string d); }
public static class Fenetre {       // la fenetre que Windows ouvre apres "Analyser et reparer" (non documentee)
    [DllImport("user32")] static extern bool SetCursorPos(int x, int y);
    [DllImport("user32")] static extern void mouse_event(uint f, int x, int y, uint d, UIntPtr e);
    [DllImport("user32")] static extern bool SetWindowPos(IntPtr h, IntPtr apres, int x, int y, int l, int t, uint f);
    public static void Devant(int h) { SetWindowPos((IntPtr)h, (IntPtr)(-1), 0, 0, 0, 0, 3); }
    public static void Clic(double x, double y) { SetCursorPos((int)x, (int)y); Thread.Sleep(300); mouse_event(2, 0, 0, 0, UIntPtr.Zero); mouse_event(4, 0, 0, 0, UIntPtr.Zero); }
    public static void Ouvrir(string d) {
        var t = new Thread(() => { try { ((IRepare)Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("a4c31131-ff70-4984-afd6-0609ced53ad6")))).Show(IntPtr.Zero, d); } catch (Exception) { } });
        t.SetApartmentState(ApartmentState.STA); t.IsBackground = true; t.Start();
    }
}
'@
$tout = [Windows.Automation.Condition]::TrueCondition; $racine = [Windows.Automation.AutomationElement]::RootElement
function Elements($d) {     # la fenetre de ce volume seulement
    foreach ($w in $racine.FindAll('Children', $tout)) { if ($w.Current.ClassName -eq '#32770' -and $w.Current.Name -like "*($d)*") { [Fenetre]::Devant($w.Current.NativeWindowHandle); $w.FindAll('Descendants', $tout) } }
}
function Textes($d) { @(Elements $d | ForEach-Object { $_.Current.Name } | Where-Object { $_ }) -join ' | ' }
function Presser($d, $nom) {
    $e = Elements $d | Where-Object { $_.Current.Name -match $nom -and $_.Current.ControlType.ProgrammaticName -notlike '*Text*' } | Select-Object -First 1
    if ($e) { $r = $e.Current.BoundingRectangle; [Fenetre]::Clic($r.X + $r.Width / 2, $r.Y + $r.Height / 2) }; [bool]$e
}
function Appui($d, $nom) {
    foreach ($e in Elements $d) {
        if ($e.Current.Name -notmatch $nom -or $e.Current.ControlType.ProgrammaticName -like '*Text*') { continue }
        try { $e.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke(); return 'fait' } catch { return "refuse : $($_.Exception.Message)" }
    }
    'bouton absent'
}
foreach ($d in $(if ('fenetre' -notin $sans) { $abimes })) {
    [IO.DriveInfo]::GetDrives() | Out-Null; try { [IO.Directory]::GetFileSystemEntries("$d\", '*', 'AllDirectories') | Out-Null } catch { }
    [GC]::Collect(); [GC]::WaitForPendingFinalizers()
    Voir "$d a reparer" { [Trim]::Sale($d) } '1'
    Start-Process explorer.exe "$d\"; Start-Sleep 4        # un dossier ouvert, comme chez l'utilisateur
    [Fenetre]::Ouvrir("$d\")
    for ($i = 0; $i -lt 20 -and -not (Elements $d); $i++) { Start-Sleep -Milliseconds 500 }; Start-Sleep 1
    Note "   $(Textes $d)"
    Voir "$d, la fenetre propose de reparer" { Presser $d '^(Repair|R.parer)' }
    # Un clic peut se perdre quand une autre fenetre passe devant : on recommence tant que la question est encore la.
    for ($i = 1; $i -le 40 -and (Textes $d) -notmatch 'Close|Fermer|Details'; $i++) { Start-Sleep -Milliseconds 500; if ($i % 10 -eq 0 -and (Textes $d) -match 'Cancel|Annuler') { Note "   nouvel appui : $(Appui $d '^(Repair|R.parer)'), a la souris $(Presser $d '^(Repair|R.parer)') ; fenetres : $(@($racine.FindAll('Children', $tout) | ForEach-Object { $_.Current.Name } | Where-Object { $_ }) -join ', ')" } }
    Note "   $(Textes $d)"
    Voir "$d, la fenetre annonce la reparation" { (Textes $d) -match 'successfully|bien .t. r.par|a .t. r.par' }
    Presser $d '^(Close|Fermer)' | Out-Null
    Voir "$d n est plus a reparer" { [Trim]::Sale($d) } '0'
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d sans anomalie apres la fenetre" { $script:code } 0
}
(New-Object -ComObject Shell.Application).Windows() | ForEach-Object { $_.Quit() }
if (Test-Path "$Kit\volformat.txt") {       # version de VolFormat a essayer, compilee ici : rien de lui dans le kit
    Note '== de l evenement a la reparation, avec la question de VolFormat'
    git clone -q https://github.com/Alfly-Alyx/VolFormat C:\essai\vf 2>&1 | Out-Null; Push-Location C:\essai\vf
    git checkout -q (Get-Content "$Kit\volformat.txt") 2>&1 | Out-Null
    if (-not (Test-Path repair)) { git checkout -q origin/repair-window 2>&1 | Out-Null }      # branche reecrite entre-temps
    Note "   $(git log -1 --format='%h %s')"; Set-Location repair
    windres repair.rc -O coff C:\essai\r.o
    gcc -municode -mwindows -static -O2 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -o "$env:ProgramFiles\VolFormat\VolRepair.exe" repair.c C:\essai\r.o -lcomctl32 -lole32 -lshell32 -lwtsapi32 -luuid
    schtasks /create /tn 'VolFormat\Repair' /xml task.xml /f | Out-Null; Pop-Location
    Voir 'question de VolFormat installee' { "$(Test-Path "$env:ProgramFiles\VolFormat\VolRepair.exe") $((Get-ScheduledTask -TaskPath '\VolFormat\' -TaskName Repair).State)" } 'True Ready'
    Add-Type -Namespace N -Name Poste -MemberDefinition '[DllImport("user32")] public static extern bool PostMessage(IntPtr h, int m, IntPtr w, IntPtr l);'
    function Attendre($d, $motif, $s = 25) {        # une fenetre qui nomme ce volume et contient ce texte
        for ($i = 0; $i -lt 2 * $s; $i++) {
            foreach ($w in $racine.FindAll('Children', $tout)) {
                if ($w.Current.ClassName -notin '#32770', 'NativeHWNDHost') { continue }
                $x = "$($w.Current.Name) | $(@($w.FindAll('Descendants', $tout) | ForEach-Object { $_.Current.Name } | Where-Object { $_ }) -join ' | ')"
                if ($x -like "*($d)*" -and $x -match $motif) { Note "   $((Get-Process -Id $w.Current.ProcessId).ProcessName) : $($x -replace '\s+', ' ')"; return $w }
            }
            Start-Sleep -Milliseconds 500
        }
    }
    function Appuyer($w, $nom) {
        if ($w) { foreach ($e in $w.FindAll('Descendants', $tout)) { if ($e.Current.Name -match $nom -and $e.Current.NativeWindowHandle) { return [N.Poste]::PostMessage([IntPtr]$e.Current.NativeWindowHandle, 0xF5, [IntPtr]0, [IntPtr]0) } } }
        $false
    }
    Vdisk 'abime.vhdx' 'detach vdisk'; Start-Sleep 1
    tar -xf "$Kit\abime.tgz" -C C:\essai
    $t = Get-Date; Vdisk 'abime.vhdx' 'attach vdisk'; Start-Sleep 3; $l = Alertes 'attach vdisk'      # dans cet ordre : memes lettres qu'avant
    Note "   lettres : $abimes $l"
    foreach ($d in $(if (Test-Path "$env:ProgramFiles\VolFormat\VolRepair.exe") { $abimes + $l[0, 1, 3, 4] })) {       # le deuxieme se decouvre a la lecture, les autres au montage
        if ($d -eq $abimes[1]) { Start-Sleep 8; try { [IO.Directory]::GetFileSystemEntries("$d\", '*', 'AllDirectories') | Out-Null } catch { }; [GC]::Collect(); [GC]::WaitForPendingFinalizers() }
        $w = Attendre $d 'scan and fix|analyser et r'; Voir "$d, la question est posee" { [bool]$w }
        Voir "$d, analyser et reparer" { Appuyer $w '^(Scan and fix|Analyser et)' }
        $w = Attendre $d 'Repair drive|R.parer le'; Voir "$d, reparer le lecteur" { Appuyer $w '^(Repair drive|R.parer le)' }
        $w = Attendre $d 'successfully|. .t. r.par'; Voir "$d, reparation annoncee" { [bool]$w }
        Appuyer $w '^(Close|Fermer)' | Out-Null; Start-Sleep 2
        Voir "$d n est plus a reparer" { [Trim]::Sale($d) } '0'
        Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "$d sans anomalie" { $script:code } 0
        Voir "$d, un seul evenement 55" { Evenements $d $t } '1'
    }
    schtasks /delete /tn 'VolFormat\Repair' /f | Out-Null
    foreach ($d in $l) { Voir "$d s ouvre apres la reparation" { Ouvrir $d } }
    [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Vdisk 'alertes.vhdx' 'detach vdisk'; Start-Sleep 1
}
if (Test-Path "$Kit\instant.tgz") {
    Note '== reparation d un volume APFS qui a des instantanes'
    tar -xf "$Kit\instant.tgz" -C C:\essai
    $deja = [IO.DriveInfo]::GetDrives().Name
    Vdisk 'instant.vhdx' 'attach vdisk'; Start-Sleep 4
    $d = @([IO.DriveInfo]::GetDrives().Name | Where-Object { $_ -notin $deja })[0].Substring(0, 2)
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir 'anomalies vues' { $script:code } 3
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir 'anomalies corrigees' { $script:code } 1
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir 'sans anomalie' { $script:code } 0
    $e = $null; $n = @(Get-ChildItem "$d\" -Recurse -Force -ErrorVariable e -ErrorAction SilentlyContinue).Count
    Note "   $n elements"; Voir 'relu en entier' { $n -gt 20 -and $e.Count -eq 0 }
    Voir 'ecriture apres reparation' { [IO.File]::WriteAllText("$d\apres.txt", 'ok'); Get-Content "$d\apres.txt" } 'ok'
    [GC]::Collect(); [GC]::WaitForPendingFinalizers()
    Vdisk 'instant.vhdx' 'detach vdisk'
}
if (Test-Path "$Kit\alertes.tgz") {
    Note '== trop abime pour etre ouvert, mal demonte sans journal, coupe pendant une ecriture'
    $t = Get-Date; $l = Alertes 'attach vdisk readonly'; Note "   disque protege en ecriture, lettres : $l"
    Voir 'protege : noms rendus' { ($l | ForEach-Object { ([IO.DriveInfo]$_).DriveFormat }) -join ' ' } $noms
    Voir 'protege : aucun evenement 55' { ($l | ForEach-Object { Evenements $_ $t }) -join ' ' } '0 0 0 0 0'
    Lancer "$Kit\apfshfs-disk.exe" "$($l[0]) /F"; Voir 'protege : reparation refusee' { $script:code -ne 0 -and $script:code -ne 1 }
    [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Vdisk 'alertes.vhdx' 'detach vdisk'; Start-Sleep 1
    $t = Get-Date; $l = Alertes 'attach vdisk'; Note "   lettres : $l"
    Voir 'noms rendus, meme illisibles' { ($l | ForEach-Object { ([IO.DriveInfo]$_).DriveFormat }) -join ' ' } $noms
    foreach ($d in $l[0], $l[3], $l[4]) {
        Voir "$d illisible : erreur 1392, comme en NTFS" { Ouvrir $d } 'erreur 1392'; Voir "$d illisible : a reparer" { [Trim]::Sale($d) } '1'
        Voir "$d illisible : ecriture refusee" { try { [IO.File]::WriteAllText("$d\x.txt", 'x'); 'ecrit' } catch { 'refuse' } } 'refuse'
    }
    Voir 'mal demonte sans journal : ouvert' { Ouvrir $l[1] }; Voir 'mal demonte sans journal : a reparer' { [Trim]::Sale($l[1]) } '1'
    Voir 'coupure rattrapee par le journal : ouvert' { Ouvrir $l[2] }; Voir 'coupure rattrapee par le journal : rien a reparer' { [Trim]::Sale($l[2]) } '0'
    Voir 'evenements 55, sauf coupure rattrapee' { ($l | ForEach-Object { Evenements $_ $t }) -join ' ' } '1 1 0 1 1'
    [GC]::Collect(); [GC]::WaitForPendingFinalizers()
    foreach ($d in $l[0], $l[1], $l[3], $l[4]) {
        Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "$d repare" { $script:code } 1
        Voir "$d s ouvre ensuite" { Ouvrir $d }; Voir "$d n est plus a reparer" { [Trim]::Sale($d) } '0'
    }
    Note '== ce que Windows en dit de lui-meme'
    Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Application'; StartTime = (Get-Date).AddMinutes(-3) } -ErrorAction SilentlyContinue |
        Where-Object { $_.Id -in 26, 55, 98, 130, 131, 132, 133, 134 -or $_.Message -match 'chkdsk|corrupt' } | Select-Object -First 12 |
        ForEach-Object { Note "   journal $($_.LogName), $($_.ProviderName) $($_.Id) : $(($_.Message -replace '\s+', ' ').Substring(0, [Math]::Min(200, ($_.Message -replace '\s+', ' ').Length)))" }
    Get-Process | Where-Object MainWindowTitle | ForEach-Object { Note "   fenetre : $($_.ProcessName), $($_.MainWindowTitle)" }
    Note "   Explorateur lance : $([bool](Get-Process explorer -ErrorAction SilentlyContinue))"
    [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Vdisk 'alertes.vhdx' 'detach vdisk'
}
if (Test-Path "$Kit\etrangers.tgz") {
    Note '== volumes qui ne sont plus a nous, ou a fonction inconnue : ni annonces abimes, ni repares, pas un octet change'
    tar -xf "$Kit\etrangers.tgz" -C C:\essai
    Add-Type -Namespace N -Name Lien -MemberDefinition '[DllImport("kernel32", CharSet = CharSet.Unicode)] public static extern bool DefineDosDeviceW(int f, string n, string t);'
    Add-Type @'
using System; using System.IO; using System.Security.Cryptography; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Brut {      // octets d'une partition, lus sur le disque
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint c, uint f, IntPtr t);
    public static string Sha(int disque, long de, long n) {
        using (var h = CreateFileW(@"\\.\PhysicalDrive" + disque, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) using (var f = new FileStream(h, FileAccess.Read, 1 << 20)) using (var s = SHA256.Create()) {
            var b = new byte[1 << 20]; f.Seek(de, SeekOrigin.Begin);
            while (n > 0) { int r = f.Read(b, 0, (int)Math.Min(n, b.Length)); if (r == 0) return "fin"; s.TransformBlock(b, 0, r, b, 0); n -= r; }
            s.TransformFinalBlock(b, 0, 0); return BitConverter.ToString(s.Hash).Replace("-", "").ToLower();
        }
    }
}
'@
    $t = Get-Date; Vdisk 'etrangers.vhdx' 'attach vdisk'; Start-Sleep 4
    $n = (Get-DiskImage C:\essai\etrangers.vhdx).Number; $k = 0
    $parts = @(Get-Partition -DiskNumber $n | Sort-Object Offset)
    foreach ($ligne in Get-Content C:\essai\etrangers.txt) {
        $nom, $fs, $sha = $ligne -split ' '; $q = $parts[$k++]; $d = 'W:'
        [N.Lien]::DefineDosDeviceW(1, $d, "\Device\Harddisk$n\Partition$($q.PartitionNumber)") | Out-Null       # Windows ne donne pas de lettre a tous
        if ($fs -eq 'RAW') { Voir "$nom, pas monte par nous" { Ouvrir $d } 'erreur 1005' }
        else { Voir "$nom, monte" { Ouvrir $d }; Voir "$nom, rien a reparer" { [Trim]::Sale($d) } '0' }
        $dll = if ($fs -eq 'RAW') { 'APFS', 'HFS+', 'HFS' } else { , $fs }
        foreach ($x in $dll) {
            $code = if ($fs -ne 'RAW' -or ($nom -like 'fusion*' -and $x -eq 'APFS')) { '3 False 50' } else { '3 False 1005' }
            Voir "$nom, chkdsk /f, DLL $x : refus" { [Chk]::Faire((Dll $x), "\??\$d", $true) } $code
        }
        [GC]::Collect(); [GC]::WaitForPendingFinalizers()
        [N.Lien]::DefineDosDeviceW(6, $d, "\Device\Harddisk$n\Partition$($q.PartitionNumber)") | Out-Null
        Voir "$nom, octets intacts" { [Brut]::Sha($n, $q.Offset, $q.Size) } $sha
    }
    Voir 'aucun evenement 55' { @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 55; StartTime = $t } -ErrorAction SilentlyContinue).Count } '0'
    Vdisk 'etrangers.vhdx' 'detach vdisk'
}
Voir 'module commun de chkdsk, pose par VolFormat' { Test-Path C:\Windows\System32\uraw.dll }
if (Test-Path C:\Windows\System32\uraw.dll) {
    Note '== vrai chkdsk, avec le module de VolFormat'
    function Chkdsk($quoi, $code, $texte, [string[]]$o) {
        $r = ('N' | & C:\Windows\System32\chkdsk.exe @o 2>&1) -join ' '; $c = $LASTEXITCODE
        Note "   $($r -replace '\s+', ' ')"; Voir "chkdsk $o, $quoi" { "$c $($r -match $texte)" } "$code True"
    }
    foreach ($d in 'P:', 'Q:', 'R:') { Chkdsk 'sain' 0 ' 0 (errors|anomalies)' $d; Chkdsk 'sain' 0 ' 0 (errors|anomalies)' $d, '/f' }
    # Un fichier ouvert : /f refuse, /x demonte. Les donnees deja ecrites restent.
    foreach ($d in 'P:', 'Q:', 'R:') {
        [IO.File]::WriteAllText("$d\essai\garde.txt", 'garde'); $x = [IO.File]::Open("$d\essai\ouvert.txt", 'Create'); $x.Write((Octets 5000 9), 0, 5000); $x.Flush()
        Chkdsk 'occupe' 3 '(in use|utilise)' $d, '/f'
        Chkdsk 'occupe' 0 ' 0 (errors|anomalies)' $d, '/x'
        try { $x.Close() } catch { }
        Voir "$d relu apres demontage force" { "$([IO.File]::ReadAllText("$d\essai\garde.txt")) $((Get-Item "$d\essai\ouvert.txt").Length)" } 'garde 5000'
        [IO.File]::Delete("$d\essai\ouvert.txt")
    }
    "select vdisk file=C:\essai\abime.vhdx`ndetach vdisk " | Set-Content C:\essai\d.txt -Encoding ascii       # puis l'image abimee d'origine
    diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    tar -xf "$Kit\abime.tgz" -C C:\essai
    "select vdisk file=C:\essai\abime.vhdx`nattach vdisk`nrescan" | Set-Content C:\essai\d.txt -Encoding ascii
    diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 4
    foreach ($d in $abimes) { Chkdsk 'abime' 3 '(errors|anomalies)' $d; Chkdsk 'abime' 1 ', 0 remaining|reste 0' $d, '/f'; Chkdsk 'repare' 0 ' 0 (errors|anomalies)' $d }
    "create vdisk file=C:\essai\n.vhdx maximum=200 type=expandable", 'attach vdisk', 'create partition primary', 'assign letter=N', 'format fs=ntfs quick' | Set-Content C:\essai\d.txt -Encoding ascii
    diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1; Chkdsk 'volume NTFS, toujours verifie par Windows' 0 'NTFS' 'N:', '/scan'
    'select vdisk file=C:\essai\n.vhdx', 'detach vdisk' | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null
}
"select vdisk file=C:\essai\abime.vhdx`ndetach vdisk" | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null
Note '== optimisation automatique'
$win = @{ TaskPath = '\Microsoft\Windows\Defrag\'; TaskName = 'ScheduledDefrag' }; $nous = @{ TaskPath = '\APFS-HFS+\'; TaskName = 'Optimisation' }
Export-ScheduledTask @win
$avant = (Get-ScheduledTask @win).State; Note "   ScheduledDefrag ici : $avant"
& powershell -NoProfile -ExecutionPolicy Bypass -File "$Kit\optimisation.ps1" -Dossier $Kit
Export-ScheduledTask @nous
function Regles($t) { $x = ([xml](Export-ScheduledTask @t)).Task.Settings; ($x.ChildNodes | Where-Object { $_.LocalName -ne 'Enabled' } | ForEach-Object { $_.OuterXml } | Sort-Object) -join "`n" }
Voir 'memes reglages que la tache de Windows' { Regles $nous } (Regles $win)
Disable-ScheduledTask @win | Out-Null
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'optimisation de Windows desactivee : rien' { $script:code -eq 0 -and $script:sortie -notmatch 'Volume\{' }
Enable-ScheduledTask @win | Out-Null
$m = Get-ScheduledTask @win; $m.Settings.MaintenanceSettings.Period = 'P1D'; $m | Set-ScheduledTask | Out-Null
Start-ScheduledTask @nous; Start-Sleep 2       # comme celle de Windows, elle attend l'inactivite du PC
Voir 'tache acceptee par Windows' { (Get-ScheduledTask @nous).State -in 'Queued', 'Running', 'Ready' }
Stop-ScheduledTask @nous
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'
Voir 'frequence choisie dans Windows reprise' { (Get-ScheduledTask @nous).Settings.MaintenanceSettings.Period } 'P1D'
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'TRIM une fois par mois' { ([regex]::Matches($script:sortie, 'moins d.un mois|less than a month')).Count } 3
Remove-Item HKLM:\SOFTWARE\ApfsHfs\Optimisation -Recurse
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'TRIM de nos trois volumes, et eux seuls' { ([regex]::Matches($script:sortie, 'signales au disque|reported to the disk')).Count } 3
if ($avant -eq 'Disabled') { Disable-ScheduledTask @win | Out-Null }
& powershell -NoProfile -ExecutionPolicy Bypass -File "$Kit\optimisation.ps1" -Retirer
Voir 'tache retiree' { @(Get-ScheduledTask -TaskPath '\APFS-HFS+\' -ErrorAction SilentlyContinue).Count } 0
Note '== defragmentation par notre outil'
foreach ($d in 'P:', 'Q:', 'R:') {
    $m1 = "$d\essai\m1.bin"; $m2 = "$d\essai\m2.bin"
    for ($i = 0; $i -lt 120; $i++) {
        foreach ($m in $m1, $m2) { $x = [IO.File]::Open($m, 'Append'); $x.Write((Octets 5000 ($i + 1)), 0, 5000); $x.Close() }
    }
    $somme[$m1] = Hache $m1
    # Fichier garde ouvert, avec des donnees encore en memoire, pendant le deplacement.
    $x = [IO.File]::Open($m2, 'Open', 'ReadWrite', 'ReadWrite'); $x.Position = 40000; $x.Write((Octets 9000 5), 0, 9000); $x.Flush()
    Lancer "$Kit\apfshfs-disk.exe" "$d /A /V"
    Voir "fichiers en morceaux sur $d" { $script:sortie -match 'm1.bin' -and $script:sortie -match 'm2.bin' }
    Lancer "$Kit\apfshfs-disk.exe" "$d /D /V"
    Voir "defragmentation de $d" { $script:code } 0
    $x.Position = 200000; $x.Write((Octets 9000 6), 0, 9000); $x.Close()
    Lancer "$Kit\apfshfs-disk.exe" "$d /A"
    Voir "plus de morceaux sur $d" { $script:sortie -match ' 0 (en plusieurs|fragmented)' }
    $b = [byte[]]::new(600000); for ($i = 0; $i -lt 120; $i++) { [Array]::Copy((Octets 5000 ($i + 1)), 0, $b, $i * 5000, 5000) }
    Voir "m1 intact sur $d" { Hache $m1 } (Empreinte $b)
    [Array]::Copy((Octets 9000 5), 0, $b, 40000, 9000); [Array]::Copy((Octets 9000 6), 0, $b, 200000, 9000)
    Voir "m2 intact sur $d" { Hache $m2 } (Empreinte $b)
    $somme[$m2] = Hache $m2
    Lancer "$Kit\apfshfs-disk.exe" "$d"
}
Note '== deux optimisations en meme temps'
$env:APFSHFS_PAUSE = 1
$un = Start-Process "$Kit\apfshfs-disk.exe" 'Q: /L' -PassThru -WindowStyle Hidden; $null = $un.Handle; Start-Sleep 1
Remove-Item Env:APFSHFS_PAUSE
Lancer "$Kit\apfshfs-disk.exe" 'R: /D'; Voir 'seconde optimisation refusee sur le meme disque' { $script:code } 4
Lancer "$Kit\apfshfs-disk.exe" 'R: /A'; Voir 'analyse permise' { $script:code } 0
$null = $un.WaitForExit(15000); Voir 'premiere menee a bien' { $un.ExitCode } 0
Lancer "$Kit\apfshfs-disk.exe" 'R: /D'; Voir 'permise ensuite' { $script:code } 0
foreach ($x in @(('APFS', 'P:'), ('HFS+', 'Q:'), ('HFS', 'R:'))) {
    $i = Get-ItemProperty "HKLM:\SOFTWARE\VolFormat\Checkers\$($x[0])"
    foreach ($a in 'Arguments', 'Analyze', 'Defrag', 'Trim') {
        Lancer $i.OptimizeProgram $i."Optimize$a".Replace('%1', $x[1]); Voir "defrag commun, $($x[0]) $a" { $script:code } 0
        Lancer $i.OptimizeProgram $i."Optimize$a".Replace('%1', 'C:'); Voir "defrag commun, $($x[0]) $a, C: refuse" { $script:code } 2
    }
}
Note '== optimisation automatique, disque annonce a plateaux'
$m3 = 'Q:\essai\m3.bin'; $m4 = 'Q:\essai\m4.bin'
for ($i = 0; $i -lt 60; $i++) { foreach ($m in $m3, $m4) { $x = [IO.File]::Open($m, 'Append'); $x.Write((Octets 20000 ($i + 1)), 0, 20000); $x.Close() } }
$somme[$m3] = Hache $m3; $somme[$m4] = Hache $m4
$env:APFSHFS_PLATEAUX = 1
Enable-ScheduledTask @win | Out-Null
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'defragmentation automatique au-dela de 10 %' { $script:code -eq 0 -and $script:sortie -match '2 (rassembles|gathered)' }
Lancer "$Kit\apfshfs-disk.exe" '/AUTO'; Voir 'rien en dessous de 10 %' { $script:code -eq 0 -and $script:sortie -notmatch 'rassembles|gathered' }
if ($avant -eq 'Disabled') { Disable-ScheduledTask @win | Out-Null }
Remove-Item Env:APFSHFS_PLATEAUX
Voir 'contenu garde' { (Hache $m3) + (Hache $m4) } ($somme[$m3] + $somme[$m4])
Note '== debranchement puis rebranchement'
Disque @('detach vdisk') | Out-Null
Brancher | Out-Null
foreach ($f in $somme.Keys | Sort-Object) { Voir "retrouve $f" { Hache $f } $somme[$f] }
Disque @('detach vdisk') | Out-Null
Note '== retrait'
Retirer
Voir 'fichiers retires' { (Get-ChildItem $prog -Force -ErrorAction SilentlyContinue).Name -join ' ' } ''
Voir 'taches retirees' { @(Get-ScheduledTask -ErrorAction SilentlyContinue | Where-Object { $_.TaskPath -match 'APFS' }).Count } 0
Voir 'DLL retirees de System32' { ('uapfs', 'uhfs+', 'uhfs' | ForEach-Object { Test-Path "C:\Windows\System32\$_.dll" }) -join ' ' } 'False False False'
Voir 'formats retires de VolFormat' { @(Get-ChildItem $cleVF -ErrorAction SilentlyContinue).Count } 0
Voir 'texte des evenements retire' { Test-Path HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\System\apfshfsd } 'False'
Voir 'inscriptions chkdsk retirees' { @(Get-ChildItem HKLM:\SOFTWARE\VolFormat\Checkers -ErrorAction SilentlyContinue).Count } 0
Voir 'VolFormat garde' { Test-Path "$env:ProgramFiles\VolFormat\VolFormat.exe" }
Voir 'service retire (au redemarrage)' { $s = Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd -ErrorAction SilentlyContinue; -not $s -or $s.DeleteFlag -eq 1 }
tar -C C:\essai -czf C:\essai\retour.tgz disque.vhdx abime.vhdx $(if (Test-Path C:\essai\instant.vhdx) { 'instant.vhdx' })
$t = [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\essai\retour.tgz'))
Note "disque compresse : $($t.Length) caracteres"
if ($env:GITHUB_ACTIONS -eq 'true' -and $t.Length -lt 20000000) { '<<<DISQUE'; for ($i = 0; $i -lt $t.Length; $i += 4000) { $t.Substring($i, [Math]::Min(4000, $t.Length - $i)) }; 'DISQUE>>>' }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

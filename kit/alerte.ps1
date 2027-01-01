# Un disque abime signale a Windows : dommage trouve en cours d'usage, ou disque deja la quand une session s'ouvre. On compte les annonces
# « media parti » et « media revenu » recues par un programme abonne au volume ; la question de Windows elle-meme n'existe pas sur Server.
# usage.vhdx : HFS+, HFS et APFS sains au montage, abimes plus loin (abimer_feuille.py) ; HFS+ abime des le montage ; HFS+ sain.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
tar -xf "$Kit\usage.tgz" -C C:\essai
Add-Type @'
using System; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public class Suivi {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] delegate int Rappel(IntPtr n, IntPtr c, int action, IntPtr data, int taille);
    [DllImport("cfgmgr32")] static extern int CM_Register_Notification(byte[] filtre, IntPtr c, Rappel r, out IntPtr n);
    [DllImport("cfgmgr32")] static extern int CM_Unregister_Notification(IntPtr n);
    static readonly Guid Parti = new Guid("d07433c1-a98e-11d2-917a-00a0c9068ff3"), Revenu = new Guid("d07433c0-a98e-11d2-917a-00a0c9068ff3");
    int partis, revenus, ordre; Rappel r; IntPtr n; public string Etat = "abonne";
    public Suivi(string d) {
        r = (a, b, action, data, taille) => {
            if (action == 6) {
                var g = (Guid)Marshal.PtrToStructure(new IntPtr(data.ToInt64() + 8), typeof(Guid));
                if (g == Parti) { partis++; } else if (g == Revenu) { if (++revenus > partis) ordre++; }
            }
            return 0;
        };
        using (var h = CreateFile(@"\\.\" + d, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            var f = new byte[416]; f[0] = 0xA0; f[1] = 1; f[8] = 1;     /* CM_NOTIFY_FILTER, DEVICEHANDLE */
            BitConverter.GetBytes(h.DangerousGetHandle().ToInt64()).CopyTo(f, 16);
            int e = h.IsInvalid ? -Marshal.GetLastWin32Error() : CM_Register_Notification(f, IntPtr.Zero, r, out n);
            if (e != 0) Etat = "abonnement refuse " + e;
        }
    }
    /* "partis revenus" depuis la derniere lecture. Attend jusqu'a s secondes qu'il y en ait. */
    public string Lire(int s) {
        if (Etat != "abonne") return Etat;
        for (int i = 0; i < 10 * s && revenus == 0; i++) Thread.Sleep(100);
        Thread.Sleep(300); string x = partis + " " + revenus + (ordre > 0 ? " mauvais ordre" : ""); partis = revenus = ordre = 0; return x;
    }
    public void Fin() { if (Etat == "abonne") CM_Unregister_Notification(n); Etat = "fini"; }
}
public static class Feuille {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, IntPtr p, uint m);
    static uint B4(byte[] b, int o) { return (uint)(b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]); }
    /* Abime la troisieme feuille du catalogue d'un volume HFS+ fait ici (catalogue d'un seul tenant), puis le demonte : elle decrit des
       fichiers de d. Creer un fichier a la racine touche la premiere, la deuxieme au plus, et la derniere. */
    public static string Abimer(string d) {
        int n; var b = new byte[4096]; var t = new byte[8192];
        using (var h = CreateFile(@"\\.\" + d, 0xC0000000, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) {
            for (int i = 0; !DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero); i++) { if (i == 40) return "verrou " + Marshal.GetLastWin32Error(); Thread.Sleep(250); }
            if (!ReadFile(h, b, 4096, out n, IntPtr.Zero)) return "lecture " + Marshal.GetLastWin32Error();
            long at = (long)B4(b, 1024 + 288) * B4(b, 1024 + 40); SetFilePointerEx(h, at, IntPtr.Zero, 0); if (!ReadFile(h, t, 8192, out n, IntPtr.Zero)) return "catalogue " + Marshal.GetLastWin32Error();
            int noeud = t[32] << 8 | t[33]; long o = at + (long)B4(t, 24) * noeud; if (noeud > 8192) return "noeud " + noeud;
            for (int i = 0; i < 3; i++) {
                if (i > 0) o = at + (long)B4(t, 0) * noeud;
                SetFilePointerEx(h, o, IntPtr.Zero, 0); if (!ReadFile(h, t, 8192, out n, IntPtr.Zero) || t[8] != 0xff) return "feuille " + i + " " + t[8];
            }
            t[8] = 7; SetFilePointerEx(h, o, IntPtr.Zero, 0); if (!WriteFile(h, t, 8192, out n, IntPtr.Zero)) return "ecriture " + Marshal.GetLastWin32Error();
            DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero); return "abime";
        }
    }
}
'@
function Parcourir($d) { $n = 0; $pile = New-Object Collections.Stack; $pile.Push("$d\"); while ($pile.Count) { $x = $pile.Pop(); try { foreach ($e in [IO.Directory]::GetFileSystemEntries($x)) { $n++; if ([IO.Directory]::Exists($e)) { $pile.Push($e) } } } catch { } }; $n }
function Ouvrir($d) { try { $x = [IO.File]::Open("$d\ouvert.bin", 'Create', 'ReadWrite', 'Read'); $x.Write((Octets 300000 4), 0, 300000); $x.Flush($true); $x } catch { Note "   $d : $($_.Exception.InnerException.Message)"; $null } }
# Le fichier ouvert avant l'alerte s'ecrit et se relit encore apres.
function Encore($x) { $x.Position = 300000; $x.Write((Octets 5000 5), 0, 5000); $x.Flush($true); $x.Position = 0; $b = [byte[]]::new(305000); $l = $x.Read($b, 0, 305000); $v = (Octets 300000 4) + (Octets 5000 5); "$l $([Linq.Enumerable]::SequenceEqual([byte[]]$b, [byte[]]$v))" }
. "$Kit\coffre.ps1"
Voir 'tache a l ouverture de session' { "$((Get-ScheduledTask -TaskPath '\APFS-HFS+\' -TaskName 'Alerte').State)" } 'Ready'

$noms = 'HFS+', 'HFS', 'APFS', 'HFS+ deja abime', 'HFS+ sain'
function Brancher {
    Disque 'usage' 'attach vdisk' | Out-Null; Start-Sleep 5; $n = (Get-DiskImage C:\essai\usage.vhdx).Number
    $script:l = @(Get-Partition -DiskNumber $n | Sort-Object Offset | ForEach-Object { "$($_.DriveLetter):" })
}
Brancher; Note "== dommage trouve en cours d'usage : $l"
$s = $l | ForEach-Object { New-Object Suivi $_ }
0..4 | ForEach-Object { $i = $_; Voir "$($noms[$i]) : reponse au montage" { [Cle]::Sale($l[$i]) } $(if ($i -eq 3) { '1' } else { '0' }) }
$ouverts = 0..2 | ForEach-Object { Ouvrir $l[$_] }
Start-Sleep 6; 0..4 | ForEach-Object { $i = $_; Voir "$($noms[$i]) : rien annonce avant" { $s[$i].Lire(0) } '0 0' }
foreach ($i in 0..4) {
    $n = Parcourir $l[$i]; Note "   $($noms[$i]) : $n noms"
    Voir "$($noms[$i]) : annonce une fois" { $s[$i].Lire($(if ($i -lt 3) { 12 } else { 5 })) } $(if ($i -lt 3) { '1 1' } else { '0 0' })
    Voir "$($noms[$i]) : reponse ensuite" { [Cle]::Sale($l[$i]) } $(if ($i -lt 4) { '1' } else { '0' })
    Voir "$($noms[$i]) : meme lettre" { [Cle]::Infos("$($l[$i])\") -notmatch 'erreur' }
}
0..2 | ForEach-Object { $i = $_; Voir "$($noms[$i]) : fichier ouvert toujours bon" { Encore $ouverts[$i] } '305000 True'; Voir "$($noms[$i]) : ecriture toujours possible" { Creer "$($l[$i])\apres.txt" } 'ecrit' }
0..4 | ForEach-Object { $i = $_; $null = Parcourir $l[$i] }; Start-Sleep 5
0..4 | ForEach-Object { $i = $_; Voir "$($noms[$i]) : pas d'autre annonce" { $s[$i].Lire(0) } '0 0' }

Note '== ouverture de session (tache planifiee, puis lancement de l''Explorateur)'
$t = Get-Date; Start-ScheduledTask -TaskPath '\APFS-HFS+\' -TaskName 'Alerte'; Start-Sleep 2; Get-Process explorer -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep 2
if (-not (Get-Process explorer -ErrorAction SilentlyContinue)) { Start-Process explorer.exe }
0..4 | ForEach-Object { $i = $_; Voir "$($noms[$i]) : annonce a l'ouverture de session" { $s[$i].Lire($(if ($i -lt 1) { 45 } else { 3 })) } $(if ($i -lt 4) { '1 1' } else { '0 0' }) }
Note "   $([int]((Get-Date) - $t).TotalSeconds) s apres l'ouverture"
for ($k = 0; $k -lt 20 -and (Get-ScheduledTask -TaskPath '\APFS-HFS+\' -TaskName 'Alerte').State -eq 'Running'; $k++) { Start-Sleep 1 }
Voir 'tache finie' { (Get-ScheduledTaskInfo -TaskPath '\APFS-HFS+\' -TaskName 'Alerte').LastTaskResult } 0
0..2 | ForEach-Object { $i = $_; Voir "$($noms[$i]) : fichier ouvert toujours bon apres" { Encore $ouverts[$i] } '305000 True'; $ouverts[$i].Close() }
$s | ForEach-Object { $_.Fin() }

Note '== rebranche'
Disque 'usage' 'detach vdisk' | Out-Null; Brancher; Note "   $l"
$s = $l | ForEach-Object { New-Object Suivi $_ }
0..4 | ForEach-Object { $i = $_; Voir "$($noms[$i]) : reponse au montage suivant" { [Cle]::Sale($l[$i]) } $(if ($i -in 0, 1, 3) { '1' } else { '0' }) }       # APFS n'a pas de place pour le noter
0..4 | ForEach-Object { $i = $_; $null = Parcourir $l[$i]; Voir "$($noms[$i]) : annonces" { $s[$i].Lire($(if ($i -eq 2) { 12 } else { 4 })) } $(if ($i -eq 2) { '1 1' } else { '0 0' }) }
$s | ForEach-Object { $_.Fin() }

Note '== arrache pendant l''alerte'
foreach ($k in 1..12) { Disque 'usage' 'detach vdisk' | Out-Null; Disque 'usage' 'attach vdisk' | Out-Null; Start-Sleep 3; $null = Parcourir $l[2]; Start-Sleep -Milliseconds (150 * $k) }
Disque 'usage' 'detach vdisk' | Out-Null; Brancher; Voir 'toujours la' { ([Cle]::Infos("$($l[2])\")) -match '^APFS' }

Note '== reparation'
0..3 | ForEach-Object {
    $i = $_; $x = $l[$i]
    Lancer "$Kit\apfshfs-disk.exe" "$x /F"; Voir "$($noms[$i]) : repare" { $script:code } 1
    Voir "$($noms[$i]) : plus rien a annoncer" { [Cle]::Sale($x) } '0'
    $v = New-Object Suivi $x; $null = Parcourir $x; Voir "$($noms[$i]) : aucune annonce apres reparation" { $v.Lire(4) } '0 0'; $v.Fin()
    Voir "$($noms[$i]) : ecriture" { Creer "$x\repare.txt" } 'ecrit'
    if ($i -lt 3) { Voir "$($noms[$i]) : fichier ecrit pendant l'alerte" { $b = [IO.File]::ReadAllBytes("$x\ouvert.bin"); $w = (Octets 300000 4) + (Octets 5000 5); [Linq.Enumerable]::SequenceEqual([byte[]]$b, [byte[]]$w) } }
}
Disque 'usage' 'detach vdisk' | Out-Null

function Suivre($quoi, $d, $etat) {      # HFS+ sain, rempli, puis abime
    New-Item -ItemType Directory "$d\d" | Out-Null; 1..300 | ForEach-Object { [IO.File]::WriteAllText("$d\d\fichier-$_.txt", "contenu $_") }; [IO.File]::WriteAllBytes("$d\a.bin", (Octets 200000 9)); Write-VolumeCache $d[0] -ErrorAction SilentlyContinue
    Voir "$quoi : abimer" { [Feuille]::Abimer($d) } 'abime'; Start-Sleep 2
    Voir "$quoi : sain en apparence" { [Cle]::Sale($d) } '0'; $v = New-Object Suivi $d; Note "   $($v.Etat)"; $x = Ouvrir $d
    $n = Parcourir $d; $a = $v.Lire(12); Note "   $n noms, annonces : $a"
    Voir "$quoi : reponse ensuite" { [Cle]::Sale($d) } '1'; Voir "$quoi : etat" $etat
    Voir "$quoi : fichier ouvert toujours bon" { Encore $x } '305000 True'; $x.Close(); $v.Fin()
    Voir "$quoi : fichier lu" { [Linq.Enumerable]::SequenceEqual([byte[]][IO.File]::ReadAllBytes("$d\a.bin"), [byte[]](Octets 200000 9)) }
    Lancer "$Kit\apfshfs-disk.exe" "$d /F"; Voir "$quoi : repare" { $script:code } 1; Voir "$quoi : apres reparation" { "$([Cle]::Sale($d)) $(Creer "$d\repare.txt")" } '0 ecrit'
    $script:annonces = $a
}
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
Note '== sous VeraCrypt'
Voir 'conteneur cree' { Vera 'VeraCrypt Format.exe' '/create C:\essai\c.hc /size 100M /password essai-seulement /encryption AES /hash sha-512 /filesystem None /silent' } 0
Voir 'conteneur monte' { Monter 'c' } 0
Voir 'formatage' { [Fmt]::Faire($dll, '\??\V:', 'HFS+ journaled', 'Coffre') } 0; Start-Sleep 3
Suivre 'VeraCrypt' 'V:' { Test-Path V:\ }; Voir 'VeraCrypt : Windows n y transmet aucune annonce de media' { $script:annonces } 'abonnement refuse 31'     # peripherique hors Plug and Play
Voir 'demonte par VeraCrypt' { Demonter } 0

Note '== sous BitLocker'
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Start-Service BDESVC -ErrorAction SilentlyContinue; Note "   $($r.ExitCode)"
$mot = ConvertTo-SecureString "Zz9-$([guid]::NewGuid())" -AsPlainText -Force
'create vdisk file=C:\essai\p.vhdx maximum=148 type=expandable', 'attach vdisk', 'create partition primary size=128', 'assign letter=P' | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
Format-Volume -DriveLetter P -FileSystem NTFS -Confirm:$false | Out-Null; Enable-BitLocker -MountPoint 'P:' -PasswordProtector -Password $mot -UsedSpaceOnly -EncryptionMethod XtsAes128 -WarningAction SilentlyContinue | Out-Null
for ($i = 0; $i -lt 90 -and (Get-BitLockerVolume 'P:').VolumeStatus -ne 'FullyEncrypted'; $i++) { Start-Sleep 1 }
Voir 'formatage' { [Fmt]::Faire($dll, '\??\P:', 'HFS+ journaled', 'Coffre') } 0; Start-Sleep 3
Suivre 'BitLocker' 'P:' { $b = Get-BitLockerVolume 'P:'; "$($b.VolumeStatus) $($b.LockStatus)" -eq 'FullyEncrypted Unlocked' }; Voir 'BitLocker : annonce une fois' { $script:annonces } '1 1'
Voir 'BitLocker : verrouille, deverrouille' { Lock-BitLocker -MountPoint 'P:' -ForceDismount -ErrorAction Stop | Out-Null; (Unlock-BitLocker -MountPoint 'P:' -Password $mot -ErrorAction Stop).LockStatus } 'Unlocked'
Voir 'BitLocker : fichier relu' { (Get-Item 'P:\a.bin').Length } 200000
Disque 'p' 'detach vdisk' | Out-Null
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

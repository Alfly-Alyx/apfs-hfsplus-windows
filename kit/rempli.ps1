# BitLocker active sur un volume qui a deja un contenu (apfshfs-disk X: /BITLOCKER) : aucun fichier ne change, et le volume reste le notre.
# -Coupes (rempli-coupes.ps1) : le disque est debranche a tout moment de l'operation.
param([string]$Kit, [switch]$Coupes)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_" { $false }; continue }
. "$Kit\rempli-outils.ps1"
. Poser
$r = Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools; Note "   BitLocker : $($r.ExitCode) ; redemarrage : $($r.RestartNeeded)"
Start-Service BDESVC -ErrorAction SilentlyContinue; Import-Module BitLocker -WarningAction SilentlyContinue
$script:depuis = Get-Date

if (-not $Coupes) {
    Note '== la commande ne fait rien'
    Faire 'rien' 'APFS' 300
    $p = Start-Process "$Kit\apfshfs-disk.exe" 'V: /BITLOCKER ping -n 6 127.0.0.1' -NoNewWindow -PassThru -RedirectStandardOutput C:\essai\o.txt; $null = $p.Handle; Start-Sleep 3
    Voir 'deguise sur le disque' { Premier } 'masque'; Voir 'un programme voit APFS' { Vu } 'APFS'; Bons 'pendant'; [IO.File]::WriteAllText('V:\ecrit', 'pendant')
    $null = $p.WaitForExit(60000); Voir 'code' { $p.ExitCode } 3; Voir 'remis' { Premier } 'APFS'
    $p = Start-Process "$Kit\apfshfs-disk.exe" 'V: /BITLOCKER ping -n 60 127.0.0.1' -NoNewWindow -PassThru -RedirectStandardOutput C:\essai\o.txt; Start-Sleep 2
    Voir 'deguise' { Premier } 'masque'; Stop-Process -Id $p.Id -Force; Start-Sleep 1; Voir 'programme arrete de force : remis' { Premier } 'APFS'
    $p = Start-Process "$Kit\apfshfs-disk.exe" 'V: /BITLOCKER ping -n 60 127.0.0.1' -NoNewWindow -PassThru -RedirectStandardOutput C:\essai\o.txt; Start-Sleep 2
    Voir 'deguise encore' { Premier } 'masque'; Detacher; Revenir; Voir 'debranche pendant ce temps : remis' { "$([Cle]::Infos('V:\')) $(Premier)" } 'APFS Rempli APFS'; Bons 'debranche'; Sain 'debranche'; Tracer 10; Detacher
    foreach ($f in $types.Keys) {
        foreach ($utile in 'oui', 'non') {
            Note "== $f, espace utilise seulement : $utile"; $script:depuis = Get-Date
            Faire "a$($types[$f] -replace '\W', '')$utile" $f 300; $null = [B]::Trace('V:')
            $p = Activer $utile; $vus = @(); $t = Get-Date
            while (-not $p.HasExited -and ((Get-Date) - $t).TotalSeconds -lt 120) { $q = Premier; if ($q -ne $vus[-1]) { $vus += $q }; Start-Sleep -Milliseconds 50 }
            Note "   premier secteur du disque : $($vus -join ', puis ') ; $(Reponse)"; Voir 'code' { $p.ExitCode } 0
            Voir 'chiffre' { Finir } 'FullyEncrypted'; Tracer; Evts
            Voir 'premier secteur' { Premier } 'BitLocker'; Note "   zones : $([B]::Zones("\\.\PhysicalDrive$(Numero)", 1MB))"
            Voir 'le notre, en ecriture' { [Cle]::Infos('V:\') } "$($types[$f]) Rempli"; Bons 'chiffre'
            Voir 'verrouille' { (Lock-BitLocker V: -ForceDismount).LockStatus } 'Locked'; Voir 'deverrouille' { (Unlock-BitLocker V: -Password $mot).LockStatus } 'Unlocked'; Start-Sleep 1
            Voir 'le notre, en ecriture' { [Cle]::Infos('V:\') } "$($types[$f]) Rempli"; Bons 'deverrouille'
            Detacher; Revenir; Voir 'rebranche' { "$([Cle]::Infos('V:\')) $(Premier)" } "$($types[$f]) Rempli BitLocker"; Bons 'rebranche'; Sain 'rebranche'
            1..40 | ForEach-Object { [IO.File]::WriteAllBytes("V:\apres$_.bin", (Octets (300000 + $_) $_)); $script:sommes["V:\apres$_.bin"] = Hache "V:\apres$_.bin" }
            Detacher; Revenir; Bons 'ecrit apres'; Sain 'ecrit apres'
            Lancer "$Kit\apfshfs-disk.exe" 'V: /BITLOCKER cmd /c exit'; Voir 'deja active' { "$script:code $((Get-Content C:\essai\sortie.txt.err -Raw) -match 'already protected')" } '3 True'
            if ($utile -eq 'oui') {
                $script:depuis = Get-Date; Disable-BitLocker V: | Out-Null; foreach ($i in 1..180) { if ((Etat) -match '^(FullyDecrypted.*| )$') { break }; Start-Sleep 1 }; Start-Sleep 3
                Voir 'desactive' { Etat } ' '      # sans BitLocker, Windows ne connait plus ce format et ne rend rien; Bons 'desactive'; Evts; Detacher; Revenir; Voir 'rebranche' { "$([Cle]::Infos('V:\')) $(Premier)" } "$($types[$f]) Rempli $($types[$f])"; Bons 'desactive, rebranche'; Sain 'desactive'
                Note "   restent : $((Get-ChildItem 'V:\System Volume Information' -Force -ErrorAction SilentlyContinue | ForEach-Object Name) -join ', ')"
            }
            Detacher
        }
    }
    foreach ($f in $types.Keys) {
        foreach ($reste in 12, 0) {
            Note "== $f, $reste Mo libres"; $script:depuis = Get-Date
            Faire "p$($types[$f] -replace '\W', '')$reste" $f 300; $g = New-Object Random 9; $b = New-Object byte[] 1MB; $i = 0
            while ((New-Object IO.DriveInfo V).AvailableFreeSpace -gt $reste * 1MB) { $g.NextBytes($b); $i++; $x = "V:\plein$i"; try { [IO.File]::WriteAllBytes($x, $b) } catch { Remove-Item $x -ErrorAction SilentlyContinue; break }; $script:sommes[$x] = Hache $x }
            if (-not $reste) { $b = New-Object byte[] 4096; try { foreach ($k in 1..3000) { $g.NextBytes($b); $x = "V:\petit$k"; [IO.File]::WriteAllBytes($x, $b); $script:sommes[$x] = Hache $x } } catch { $script:sommes.Remove($x); Remove-Item $x -ErrorAction SilentlyContinue } }
            Write-VolumeCache V; Note "   libre : $((New-Object IO.DriveInfo V).AvailableFreeSpace) octets, $($script:sommes.Count) fichiers"
            $p = Activer 'non'; $null = $p.WaitForExit(120000); Note "   code $($p.ExitCode) ; $(Reponse) ; $(Finir)"
            if ($reste) { Voir 'chiffre' { Etat } 'FullyEncrypted Unlocked' } else { Note "   sans place libre : $(Etat), premier secteur $(Premier)"; Evts }
            Bons 'rempli'; Voir 'le notre' { [Cle]::Infos('V:\') -like "$($types[$f]) Rempli*" }
            Detacher; Revenir; Voir 'rebranche' { [Cle]::Infos('V:\') -like "$($types[$f]) Rempli*" }; Bons 'rebranche'; Sain 'rebranche'
            if ((Etat) -like 'FullyEncrypted*') { Disable-BitLocker V: | Out-Null; foreach ($i in 1..60) { if ((Etat) -like 'FullyDecrypted*') { break }; Start-Sleep 1 }; Note "   desactive : $(Etat)"; Bons 'desactive'; Detacher; Revenir; Bons 'desactive, rebranche'; Sain 'desactive' }
            Detacher
        }
    }
} else {
    $compte = @{}; $n = 0
    foreach ($f in $types.Keys) { foreach ($utile in 'oui', 'non') {
        Note "== $f, espace utilise seulement : $utile, debranche a tout moment"
        Faire "c$($types[$f] -replace '\W', '')$utile" $f 300; Detacher; Copy-Item "C:\essai\$script:nom.vhdx" C:\essai\modele.vhdx -Force
        foreach ($ms in 300, 800, 1200, 1500, 1800, 2100, 2400, 2800, 3300, 4200, 6000) {
            $n++; Copy-Item C:\essai\modele.vhdx "C:\essai\$script:nom.vhdx" -Force; Disque $script:nom 'attach vdisk' | Out-Null; Start-Sleep 1
            $p = Activer $utile; Start-Sleep -Milliseconds $ms; $q = Premier; $e = Etat; Detacher; $compte[$q]++
            Revenir; $i1 = "$([Cle]::Infos('V:\')) $(Premier)"; $a = Abimes; $e2 = Etat; $s = if ((Premier) -eq 'BitLocker') { Finir } else { $e2 }
            Lancer "$Kit\apfshfs-disk.exe" 'V: /C' | Out-Null
            $bon = $i1 -match "^$([regex]::Escape($types[$f])) Rempli ([A-Z]+\+?|BitLocker)$" -and $a -like '0 sur *' -and $script:code -eq 0 -and $s -notlike 'pas fini*'
            Voir "$ms ms : $q, $e ; ensuite $i1, $e2, $s ; abimes $a ; verification $script:code" { $bon }
            if (-not $bon) { Note "      $script:sortie"; Evts }
            if (-not $p.WaitForExit(15000)) { $p.Kill() }; Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object CommandLine -match 'activer\.ps1' | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }; Detacher
        }
        Remove-Item "C:\essai\$script:nom.vhdx", C:\essai\modele.vhdx -ErrorAction SilentlyContinue
    } }
    Note "   $n debranchements ; premier secteur a ce moment : $(@($compte.Keys | ForEach-Object { "$_ $($compte[$_])" }) -join ', ')"
}
Note "   arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

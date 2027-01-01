# Dossiers HFS+ a plusieurs noms, comme en fait Time Machine : suivis, et proteges.
# Le kit contient dossiers.tgz : NOM.vhdx (volumes faits par macOS, tests/mac/dossiers.sh) et NOM.txt (empreintes lues par macOS).
param([string]$Kit)
. "$Kit\commun.ps1"
tar -xf "$Kit\dossiers.tgz" -C C:\essai
. Poser
New-Item C:\essai\ntfs\vrai -ItemType Directory -Force | Out-Null; Set-Content C:\essai\ntfs\vrai\mots.txt x; cmd /c mklink /d C:\essai\ntfs\lien vrai | Out-Null
$suit = @(cmd /c dir /s /b /a C:\essai\ntfs\mots.txt).Count -eq 2; Note "sur NTFS, dir /s entre dans les liens de dossiers : $suit"
foreach ($n in (Get-ChildItem C:\essai\dl*.vhdx).BaseName) {
    $deja = [IO.DriveInfo]::GetDrives().Name; Disque $n 'attach vdisk' | Out-Null; Start-Sleep 5
    $d = "$([IO.DriveInfo]::GetDrives().Name | Where-Object { $_ -notin $deja })".Substring(0, 2); Note "== $n sur $d, $([IO.DriveInfo]::new($d).DriveFormat)"
    $lies = "$d\copie 1\Users\alice", "$d\copie 2\Users\alice", "$d\copie 3\Users\autre nom", "$d\copie 3\docs"
    cmd /c dir /a "$d\" "$d\copie 2\Users" "$d\copie 3"
    foreach ($l in $lies) { Voir "$l : lien de dossier" { $x = Get-Item $l -Force; "$($x.LinkType) $($x.PSIsContainer) $([IO.File]::GetAttributes($l) -match 'ReparsePoint')" } 'SymbolicLink True True' }
    # macOS a lu chaque fichier par chacun de ses noms.
    $t = @(Get-Content "C:\essai\$n.txt" -Encoding UTF8 | Where-Object { $_ })
    Voir "$($t.Count) contenus lus par tous les noms, comme sous macOS" { @($t | Where-Object { (Hache "$d\$($_.Substring(68) -replace '/', '\')") -ne $_.Substring(0, 64) }).Count } 0
    Voir 'dossiers traverses par cmd' { cmd /c dir /b "$($lies[2])\Documents\bas" } 'mots.txt'
    $vus = @(cmd /c dir /s /b /a "$d\mots.txt"); $vus | ForEach-Object { "    $_" }        # comme sur NTFS : dir entre dans les liens de dossiers, ou non
    $noms = @($vus | ForEach-Object { $_.ToLower() } | Sort-Object -Unique).Count; $attendu = if ($suit) { @($t | Where-Object { $_ -match '/mots\.txt$' }).Count } else { 1 }
    Voir "liste recursive : chaque nom une seule fois, liens suivis comme sur NTFS ($suit)" { "$($vus.Count -eq $noms) $(@($vus | Where-Object { $_ -notmatch 'Private Directory' }).Count)" } "True $(if ($suit) { $attendu } else { 0 })"
    # Proteges.
    Voir 'Remove-Item refuse' { try { Remove-Item $lies[1] -Recurse -Force -ErrorAction Stop; 'efface' } catch { 'refus' } } 'refus'
    Voir 'rmdir refuse' { cmd /c "rmdir /s /q `"$($lies[2])`" 2>nul"; Test-Path "$($lies[2])\seul.txt" }
    Voir 'del refuse' { cmd /c "attrib -r `"$($lies[3])`" /l >nul 2>nul & rmdir `"$($lies[3])`" 2>nul"; Test-Path "$($lies[3])\petit.txt" }
    Voir 'copie entiere effacee : le contenu commun reste' { cmd /c "rmdir /s /q `"$d\copie 3`" 2>nul"; "$(Test-Path "$($lies[0])\Documents\bas\mots.txt") $(Test-Path "$($lies[2])\seul.txt")" } 'True True'
    Voir 'deplacement refuse' { cmd /c "move `"$($lies[1])`" `"$d\vole`" >nul 2>nul"; "$(Test-Path "$d\vole") $(Test-Path $lies[1])" } 'False True'
    $r = (Get-ChildItem "$d\" -Force -Directory | Where-Object Name -like '.HFS+ Private Directory Data*').FullName
    Voir 'rangement cache, meme parmi les fichiers caches' { "$((Get-Item -LiteralPath $r -Force).Attributes)" } 'Hidden, System, Directory'
    $c = @(Get-ChildItem -LiteralPath $r -Force -Directory)[0].FullName        # pas de Select-Object -First : PowerShell 5.1 y garde un dossier ouvert
    Voir 'ni le rangement ni un dossier commun ne changent de nom ou de place' { @($r, $c | Where-Object { try { [IO.Directory]::Move($_, "$d\vole"); $true } catch { $false } }).Count } 0
    [IO.File]::WriteAllText("$($lies[0])\neuf.txt", 'ecrit ici'); Voir 'ecrit par un nom, lu par un autre' { Get-Content "$($lies[1])\neuf.txt" } 'ecrit ici'
    Voir 'renomme sur place' { Rename-Item $lies[1] 'alice 2'; "$(Get-Content "$($lies[1]) 2\neuf.txt")" } 'ecrit ici'
    Voir 'dossier parent deplace' { [IO.Directory]::Move("$d\copie 2", "$d\copie 1\deplacee"); Get-Content "$d\copie 1\deplacee\Users\alice 2\neuf.txt" } 'ecrit ici'
    Lancer "$Kit\apfshfs-disk.exe" "$d /C"
    if ($script:code -eq 3) { Note 'volume occupe : par ce script ?'; [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Lancer "$Kit\apfshfs-disk.exe" "$d /C"; Voir "libre des la premiere fois" { "occupe, puis $script:code" } 'libre' }
    Voir 'verification : volume sain' { $script:code } 0
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

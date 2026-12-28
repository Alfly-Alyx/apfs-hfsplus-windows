# Essai du driver sur un volume ouvert par VeraCrypt : le disque est chiffre par lui, le driver voit un volume ordinaire.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\coffre.ps1"
tar -xf "$Kit\veracrypt.tgz" -C C:\essai
$compte = @(Get-Content C:\essai\v.txt -Encoding UTF8).Count
foreach ($x in @(('APFS', 'APFS'), ('HFS+ journaled', 'HFS+'), ('HFS', 'HFS'))) {
    $n, $fs = $x; $c = $fs -replace '\+', 'p'
    Note "== $n dans un volume VeraCrypt"
    Voir 'conteneur cree' { Vera 'VeraCrypt Format.exe' "/create C:\essai\$c.hc /size 320M /password essai-seulement /encryption AES /hash sha-512 /filesystem None /silent" } 0
    Voir 'conteneur monte' { Monter $c } 0
    Voir "formatage $n" { [Fmt]::Faire((Get-ItemProperty "$cleVF\$n").Library, '\??\V:', $n, 'Coffre') } 0
    for ($t = 0; $t -lt 20 -and [Cle]::Infos('V:\') -match 'erreur'; $t++) { Start-Sleep -Milliseconds 250 }
    Voir "$fs reconnu" { [Cle]::Infos('V:\') } "$fs Coffre"
    $garde = @{}; New-Item -ItemType Directory V:\d | Out-Null
    foreach ($k in 0, 1, 4097, 70000, 3000001) { $b = Octets $k ($k + 3); [IO.File]::WriteAllBytes("V:\d\f$k", $b); [IO.File]::WriteAllBytes('C:\essai\ref', $b); $garde["V:\d\f$k"] = Hache C:\essai\ref; Voir "$k octets relus" { Hache "V:\d\f$k" } $garde["V:\d\f$k"] }
    Voir 'sans cache' { "$([Cle]::Direct('V:\d\direct1', 262144, 65536)) $([Cle]::Direct('V:\d\direct2', 65536, 4096)) $([Cle]::Direct('V:\d\direct3', 40960, 512))" } 'fait fait fait'
    $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile('V:\d\projection', 'Create', [NullString]::Value, 200000)
    $a = $m.CreateViewAccessor(); for ($j = 0; $j -lt 200000; $j += 1000) { $a.Write($j, [byte]($j / 1000 % 250 + 1)) }; $a.Flush(); $a.Dispose(); $m.Dispose()
    Voir 'projection' { $b = [IO.File]::ReadAllBytes('V:\d\projection'); $s = 0; for ($j = 0; $j -lt 200000; $j += 1000) { if ($b[$j] -eq ($j / 1000 % 250 + 1)) { $s++ } }; "$($b.Length) $s" } '200000 200'
    if ($fs -ne 'HFS') { cmd /c "mklink V:\d\lien f4097" | Out-Null; New-Item -ItemType HardLink V:\d\dur -Value V:\d\f4097 | Out-Null; Voir 'liens' { "$((Hache V:\d\lien) -eq $garde['V:\d\f4097']) $((Hache V:\d\dur) -eq $garde['V:\d\f4097'])" } 'True True' }
    # Jamais d'attente sans fin : robocopy recommence pendant des jours quand la place manque.
    robocopy C:\Windows\System32\drivers V:\copie *.sys /MT:8 /R:0 /W:0 /NP /NFL /NDL /NJH | Select-Object -Last 9 | ForEach-Object { "    $_" }
    Note "   libre : $([IO.DriveInfo]::new('V:').AvailableFreeSpace)"
    Voir 'copie a huit fils' { $l = Get-ChildItem C:\Windows\System32\drivers -Filter *.sys -File; $s = 0; foreach ($f in $l) { if ($fs -eq 'HFS' -and $f.Name.Length -gt 31) { continue }; if ((Hache $f.FullName) -ne (Hache "V:\copie\$($f.Name)")) { $s++ } }; "$($l.Count -gt 200) $s" } 'True 0'
    for ($i = 0; $i -lt 30; $i++) { foreach ($m in 'm1', 'm2') { $s = [IO.File]::Open("V:\d\$m", 'Append'); $s.Write((Octets 20000 $i), 0, 20000); $s.Close() } }
    foreach ($f in 'projection', 'direct1', 'm1', 'm2') { $garde["V:\d\$f"] = Hache "V:\d\$f" }
    Lancer "$Kit\apfshfs-disk.exe" 'V: /D'; Voir 'defragmentation' { $script:code -eq 0 -and $script:sortie -match '[1-9]\d* (rassembles|gathered)' }
    Note "   TRIM : $([Cle]::Trim('V:')) (VeraCrypt ne le transmet pas pour un conteneur dans un fichier)"
    Lancer "$Kit\apfshfs-disk.exe" 'V:'; Voir 'optimisation selon le disque' { $script:code } 0
    Lancer "$Kit\apfshfs-disk.exe" 'V: /C'; Voir 'verification' { $script:code } 0
    Lancer "$Kit\apfshfs-disk.exe" 'V: /F'; Voir 'reparation, rien a faire' { $script:code } 0
    $s = 0; foreach ($f in $garde.Keys) { if ((Hache $f) -ne $garde[$f]) { $s++; Note "   change : $f" } }; Voir 'contenus gardes' { $s } 0
    Voir 'demonte par VeraCrypt' { Demonter } 0
    Voir 'lecture seule demandee a VeraCrypt' { $null = Monter $c '/mountoption ro'; "$([Cle]::Infos('V:\')) $(Creer 'V:\x')" } "$fs Coffre lecture seule refuse 19"
    $null = Demonter; $null = Monter $c
    $s = 0; foreach ($f in $garde.Keys) { if ((Hache $f) -ne $garde[$f]) { $s++; Note "   change : $f" } }; Voir 'contenus retrouves' { $s } 0
    # Arrache : un fichier reste ouvert, une ecriture vient d'avoir lieu.
    [IO.File]::WriteAllText('V:\d\valide', 'valide'); Start-Sleep 5; $o = [IO.File]::Open('V:\d\ouvert', 'Create'); $o.Write((Octets 500000 1), 0, 500000)
    Voir 'demontage force, fichier ouvert' { Demonter '/force' } 0
    try { $o.Close() } catch { }
    $null = Monter $c
    Voir 'retrouve apres un arrachage' { "$(Get-Content V:\d\valide -Raw) $([Cle]::Sale('V:'))" } 'valide 0'
    Lancer "$Kit\apfshfs-disk.exe" 'V: /C'; Voir 'sain apres un arrachage' { $script:code } 0
    if ($fs -eq 'APFS') {
        $t0 = Get-Date
        Voir 'image abimee posee' { [Fmt]::Poser('V:', 'C:\essai\v.img') } 'fait'
        cmd /c 'dir /s V:\ >nul 2>&1'; Voir 'annonce abime' { [Cle]::Sale('V:') } '1'
        Voir 'evenement 55' { (Evenements $t0) -ge 1 }
        Lancer "$Kit\apfshfs-disk.exe" 'V: /F'; Voir 'repare' { $script:code } 1
        Voir 'plus annonce abime' { [Cle]::Sale('V:') } '0'
        Voir 'contenu repare' { [Cle]::Liste('V:', 'C:\essai\v.txt', './') } "$compte 0"
    }
    $null = Demonter
}
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

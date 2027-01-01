# Vitesses de lecture et d'ecriture, et moment ou les donnees arrivent sur le disque : nos formats et ceux de Windows, sur le
# meme disque virtuel de taille fixe. Verificateur de pilotes arrete. Mode : interne ; usb (disque declare "Suppression rapide") ;
# Vitesse sur un disque en memoire, pour mesurer le driver et non le disque : vm/refus.py vitesse.
param([string]$Kit, [string]$Mode = 'interne', [int]$Tours = 5)
. "$Kit\vitesse-commun.ps1"
$res = @{}
for ($i = 0; $i -lt $Tours; $i++) {
    for ($j = 0; $j -lt $tous.Count; $j++) {        # l'ordre tourne : la vitesse du disque de la machine varie
        $n = $tous[($i * 3 + $j) % $tous.Count]; $t = Formater $n
        try { $v = [V]::Tour('V:', 256); foreach ($c in $v.Keys) { if (-not $res["$n|$c"]) { $res["$n|$c"] = @() }; $res["$n|$c"] += $v[$c] }
            Note "T$i $n ($t) $(($v.Keys | ForEach-Object { '{0}={1:0}' -f $_, $v[$_] }) -join ' ')" } catch { Note "ECHEC $n : $($_.Exception.InnerException.Message)"; $script:rate++ }
    }
}
Note "== Medianes (min-max) sur $Tours tours"
foreach ($c in 'ecr_cache_avant_vidage', 'ecr_cache', 'ecr_directe', 'lec_cache_1Mo', 'lec_cache_64Ko', 'lec_directe', 'lec_4Ko_iops', 'ecr_4Ko_iops', 'ecr_4Ko_videe_iops', 'petits_crees', 'petits_crees_vides', 'petits_lus', 'petits_effaces') {
    Note "M|$c|$(($tous | ForEach-Object { $x = @($res["$_|$c"] | Sort-Object); '{0}={1:0} ({2:0}-{3:0})' -f $_, $x[[int][Math]::Floor($x.Count / 2)], $x[0], $x[-1] }) -join '|')"
}
foreach ($n in $tous) { $null = Formater $n; Note "V|$n|$([V]::Vidages('V:', $k))" }
Note "== Arrivee sur le disque"
foreach ($n in $tous) {
    $null = Formater $n
    try {
        Note "D|$n|1 Mo, fichier ouvert|$([V]::Delai('V:', $k, 1048576, $false))"
        Note "D|$n|1000 octets, fichier ouvert|$([V]::Delai('V:', $k, 1000, $false))"
        Note "D|$n|1000 octets, fichier ferme|$([V]::Delai('V:', $k, 1000, $true))"
        $null = logman start "NT Kernel Logger" -p "Windows Kernel Trace" "(disk)" -o C:\essai\t.etl -ets -bs 256 -nb 64 256
        $m = [V]::Compter('V:', $k, 64)
        $null = logman stop "NT Kernel Logger" -ets; $null = tracerpt C:\essai\t.etl -o C:\essai\t.csv -of CSV -y; Remove-Item C:\essai\t.etl
        $x = Get-Content C:\essai\t.csv | Where-Object { $_ -match '^\s*DiskIo' } | ForEach-Object { , ($_ -split ',\s*') } | Group-Object { $_[1].Trim() } | ForEach-Object { "$($_.Name) $($_.Count)" }
        if ($n -eq 'NTFS') { Get-Content C:\essai\t.csv | Where-Object { $_ -match 'DiskIo' } | Select-Object -First 3 | ForEach-Object { Note "   $_" } }
        $z = Get-Content C:\essai\t.csv | Where-Object { $_ -match '^\s*DiskIo,\s*Write' } | Group-Object { ($_ -split ',\s*')[-10..-1] -match '^0x000' -join ' ' } | Sort-Object Count -Descending | Select-Object -First 3 | ForEach-Object { "$($_.Count) x [$($_.Name)]" }
        Note "C|$n|64 Mo par le cache puis vidage : $m ; tous disques : $($x -join ', ') ; $($z -join ' ; ')"
    } catch { Note "ECHEC $n : $($_.Exception.Message)"; $script:rate++ }
}
Note "FIN : $rate echec(s)"; exit [Math]::Min($rate, 1)

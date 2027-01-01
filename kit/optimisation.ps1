# SPDX-License-Identifier: GPL-2.0-only
# Optimisation automatique des volumes APFS, HFS+ et HFS, calquee sur celle de Windows pour NTFS : notre tache est une
# copie de ScheduledDefrag (maintenance automatique, secteur, inactivite, delais) dont seule l'action change.
# Ensuite, apfshfs-disk /AUTO suit les reglages de Windows : "Optimiser les lecteurs" desactive ou change aussi la notre.
# Une reinstallation garde le choix de l'utilisateur.
param([string]$Dossier, [switch]$Retirer)
$ErrorActionPreference = 'Stop'
$chemin = '\APFS-HFS+\'; $nom = 'Optimisation'
$deja = Get-ScheduledTask -TaskPath $chemin -TaskName $nom -ErrorAction SilentlyContinue
if ($Retirer) {
    foreach ($t in $nom, 'Alerte') { if (Get-ScheduledTask -TaskPath $chemin -TaskName $t -ErrorAction SilentlyContinue) { Unregister-ScheduledTask -TaskPath $chemin -TaskName $t -Confirm:$false } }
    try { $s = New-Object -ComObject Schedule.Service; $s.Connect(); $s.GetFolder('\').DeleteFolder('APFS-HFS+', 0) } catch { }
    Remove-Item HKLM:\SOFTWARE\ApfsHfs\Optimisation -Recurse -ErrorAction SilentlyContinue
    exit 0
}
$regles = @'
<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>true</DisallowStartIfOnBatteries>
<StopIfGoingOnBatteries>true</StopIfGoingOnBatteries><UseUnifiedSchedulingEngine>true</UseUnifiedSchedulingEngine>
<MaintenanceSettings><Period>P7D</Period><Deadline>P1M</Deadline></MaintenanceSettings></Settings>
'@
try {
    $x = [xml](Export-ScheduledTask -TaskPath '\Microsoft\Windows\Defrag\' -TaskName ScheduledDefrag)
    if ($x.Task.Settings.MaintenanceSettings) { $regles = $x.Task.Settings.OuterXml }
} catch { }      # tache de Windows supprimee : ses reglages d'origine
$x = [xml]"<r>$regles</r>"
$s = $x.r.FirstChild
foreach ($n in @($s.ChildNodes | Where-Object { $_.LocalName -eq 'Enabled' })) { $n.InnerText = 'true' }
if ($deja -and $deja.State -eq 'Disabled') {
    $n = $s.ChildNodes | Where-Object { $_.LocalName -eq 'Enabled' } | Select-Object -First 1
    if (-not $n) { $n = $s.AppendChild($x.CreateElement('Enabled', $s.NamespaceURI)) }
    $n.InnerText = 'false'
}
$exe = [Security.SecurityElement]::Escape("$Dossier\apfshfs-disk.exe")
$texte = 'TRIM on SSDs and defragmentation on hard disks, for APFS, HFS+ and HFS volumes. Follows the settings of ScheduledDefrag.'
if ((Get-UICulture).TwoLetterISOLanguageName -eq 'fr') { $texte = 'TRIM sur les SSD et defragmentation sur les disques a plateaux, pour les volumes APFS, HFS+ et HFS. Suit les reglages de ScheduledDefrag.' }
$tache = @"
<Task version="1.4" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
<RegistrationInfo><Description>$texte</Description></RegistrationInfo>
<Principals><Principal id="S"><UserId>S-1-5-18</UserId><RunLevel>HighestAvailable</RunLevel></Principal></Principals>
$($s.OuterXml -replace ' xmlns="[^"]*"', '')
<Actions Context="S"><Exec><Command>$exe</Command><Arguments>/AUTO</Arguments></Exec></Actions>
</Task>
"@
Register-ScheduledTask -TaskPath $chemin -TaskName $nom -Force -Xml $tache | Out-Null

# A chaque ouverture de session : Windows ne demande rien de lui-meme pour un disque abime deja branche, apfshfs-disk /ALERT le lui signale.
$active = 'true'; if ((Get-ScheduledTask -TaskPath $chemin -TaskName 'Alerte' -ErrorAction SilentlyContinue).State -eq 'Disabled') { $active = 'false' }
$texte = 'At logon, lets Windows ask about a damaged APFS, HFS+ or HFS disk that is already plugged in.'
if ((Get-UICulture).TwoLetterISOLanguageName -eq 'fr') { $texte = 'A l''ouverture de session, Windows peut ainsi proposer la reparation d''un disque APFS, HFS+ ou HFS abime deja branche.' }
$tache = @"
<Task version="1.4" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
<RegistrationInfo><Description>$texte</Description></RegistrationInfo>
<Triggers><LogonTrigger><Enabled>true</Enabled></LogonTrigger></Triggers>
<Principals><Principal id="S"><UserId>S-1-5-18</UserId><RunLevel>HighestAvailable</RunLevel></Principal></Principals>
<Settings><MultipleInstancesPolicy>Queue</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT10M</ExecutionTimeLimit><Enabled>$active</Enabled></Settings>
<Actions Context="S"><Exec><Command>$exe</Command><Arguments>/ALERT</Arguments></Exec></Actions>
</Task>
"@
Register-ScheduledTask -TaskPath $chemin -TaskName 'Alerte' -Force -Xml $tache | Out-Null

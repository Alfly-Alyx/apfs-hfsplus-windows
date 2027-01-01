# Premiere ouverture de session de la machine d'essai : signature de test permise, BitLocker ajoute, puis redemarrage avec agent.ps1.
bcdedit /set testsigning on
bcdedit /set '{current}' recoveryenabled no
bcdedit /set '{current}' bootstatuspolicy ignoreallfailures
Set-Service wuauserv -StartupType Disabled
Set-MpPreference -DisableRealtimeMonitoring $true
Set-ItemProperty HKLM:\SOFTWARE\Microsoft\ServerManager DoNotOpenServerManagerAtLogon 1
$k = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'; Set-ItemProperty $k CrashDumpEnabled 3; Set-ItemProperty $k AutoReboot 1
'san policy=OnlineAll' | Set-Content C:\kit\d.txt; diskpart /s C:\kit\d.txt
Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools | Out-File C:\kit\bitlocker.txt
schtasks /create /tn agent /sc onstart /ru SYSTEM /rl HIGHEST /tr 'powershell -ExecutionPolicy Bypass -File C:\kit\vm\agent.ps1'
Restart-Computer -Force

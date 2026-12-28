# Un volume retire laisse-t-il un objet en memoire ? Compte les objets Device du noyau avant et apres des montages repetes ; NTFS sert de temoin.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\coffre.ps1"
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Objets {
    [DllImport("ntdll")] static extern int NtQueryObject(IntPtr h, int c, IntPtr b, int l, out int n);
    public static string Compter(string type) {
        IntPtr b = Marshal.AllocHGlobal(1 << 20); int n, s = NtQueryObject(IntPtr.Zero, 3, b, 1 << 20, out n); if (s != 0) return "erreur " + s.ToString("X");
        int total = Marshal.ReadInt32(b); IntPtr p = b + 8; string r = "absent";
        for (int i = 0; i < total; i++) {      /* OBJECT_TYPE_INFORMATION : nom, puis nombre d'objets */
            int l = Marshal.ReadInt16(p) & 0xffff, m = Marshal.ReadInt16(p + 2) & 0xffff; if (Marshal.PtrToStringUni(Marshal.ReadIntPtr(p + 8), l / 2) == type) r = Marshal.ReadInt32(p + 16).ToString();
            p = p + 104 + ((m + 7) & ~7);
        }
        Marshal.FreeHGlobal(b); return r;
    }
}
'@
function Compte { Start-Sleep 2; [int][Objets]::Compter('Device') }
$tours = 8
Note "   au depart : $(Compte) objets Device, $([Objets]::Compter('File')) File"
foreach ($n in 'NTFS', 'APFS', 'HFS+ journaled', 'HFS') {
    $c = $n[0] + "$($n.Length)"; $null = Vera 'VeraCrypt Format.exe' "/create C:\essai\$c.hc /size 64M /password essai-seulement /encryption AES /hash sha-512 /filesystem None /silent"
    $null = Monter $c; if ($n -eq 'NTFS') { Format-Volume -DriveLetter V -FileSystem NTFS -Confirm:$false | Out-Null } else { Voir "formatage $n" { [Fmt]::Faire((Get-ItemProperty "$cleVF\$n").Library, '\??\V:', $n, 'Coffre') } 0 }
    [IO.File]::WriteAllText('V:\x', 'x'); $null = Demonter; $null = Monter $c; $null = Demonter
    foreach ($geste in '', '/force') {
        $avant = Compte; for ($i = 0; $i -lt $tours; $i++) { $null = Monter $c; [IO.File]::WriteAllText("V:\y$i", "$i"); $null = Demonter $geste }; $apres = Compte
        Note "   $n, retire $(if ($geste) { 'de force' } else { 'normalement' }) $tours fois : $avant puis $apres objets Device"
        if ($n -ne 'NTFS') { Voir "$n $geste : aucun objet laisse" { $apres - $avant -lt $tours / 2 } }
    }
}
# Le meme disque virtuel branche et debranche.
foreach ($n in 'NTFS', 'APFS', 'HFS+ journaled') {
    @('create vdisk file=C:\essai\w.vhdx maximum=80 type=expandable', 'attach vdisk', 'create partition primary', 'assign letter=W') | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1
    if ($n -eq 'NTFS') { Format-Volume -DriveLetter W -FileSystem NTFS -Confirm:$false | Out-Null } else { Voir "formatage $n" { [Fmt]::Faire((Get-ItemProperty "$cleVF\$n").Library, '\??\W:', $n, 'Disque') } 0 }
    foreach ($i in 0, 1) { $null = Disque 'w' 'detach vdisk'; $null = Disque 'w' 'attach vdisk'; Start-Sleep 1; $null = Test-Path W:\ }
    $avant = Compte; for ($i = 0; $i -lt 5; $i++) { $null = Disque 'w' 'detach vdisk'; $null = Disque 'w' 'attach vdisk'; Start-Sleep 1; $null = Test-Path W:\ }; $apres = Compte
    Note "   $n, disque debranche 5 fois : $avant puis $apres objets Device"
    if ($n -ne 'NTFS') { Voir "$n, disque debranche : aucun objet laisse" { $apres - $avant -lt 3 } }
    $null = Disque 'w' 'detach vdisk'; Remove-Item C:\essai\w.vhdx
}
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

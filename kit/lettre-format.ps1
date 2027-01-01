# Une partition d'un type d'Apple, sans rien de lisible donc sans lettre, puis formatee par la bibliotheque de VolFormat : elle garde son type, et recoit une lettre
# aussitot et apres rebranchement. Formatee de nouveau, elle garde sa lettre ; retiree par l'utilisateur, la lettre ne revient pas.
param([string]$Kit)
. "$Kit\commun.ps1"
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fmt {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Req { public uint Size, Flags; public string Volume, FileSystem, Label; public uint Block; public IntPtr Progress, Context; }
    delegate bool Prog(IntPtr c, uint p); delegate uint Fn(ref Req r); static Prog oui = (c, p) => true;
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr LoadLibrary(string n);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string n);
    public static uint Faire(string dll, string vol, string fs, string nom) {
        var f = (Fn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(LoadLibrary(dll), "FormatVolume"), typeof(Fn));
        var r = new Req { Flags = 1, Volume = vol, FileSystem = fs, Label = nom, Progress = Marshal.GetFunctionPointerForDelegate(oui) }; r.Size = (uint)Marshal.SizeOf(r); return f(ref r);
    }
}
'@
$gpt = @{ APFS = '{7c3457ef-0000-11aa-aa11-00306543ecac}'; HFS = '{48465300-0000-11aa-aa11-00306543ecac}' }
function Lettre($n, $k, $s = 12) {      # la lettre de cette partition, ou rien au bout de $s secondes
    for ($i = 0; $i -lt 2 * $s; $i++) { $p = Get-Partition -DiskNumber $n -PartitionNumber $k -ErrorAction SilentlyContinue; if ([int]$p.DriveLetter) { return "$($p.DriveLetter):" }; Start-Sleep -Milliseconds 500 }; 'sans lettre'
}
$nb = 0
foreach ($c in @(@('GPT', 'APFS', 'APFS'), @('GPT', 'HFS', 'HFS+ journaled'), @('GPT', 'HFS', 'HFS'), @('MBR', '', 'HFS+'), @('MBR', '', 'APFS'))) {
    $style, $type, $fs = $c; $nom = "$style, $fs"; $nb++; $f = "lf$nb"; Note "== $nom"
    "create vdisk file=C:\essai\$f.vhdx maximum=200 type=expandable", 'attach vdisk' | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2
    $n = (Get-DiskImage "C:\essai\$f.vhdx").Number; Initialize-Disk -Number $n -PartitionStyle $style
    if ($style -eq 'GPT') { Get-Partition -DiskNumber $n -ErrorAction SilentlyContinue | Remove-Partition -Confirm:$false; $p = New-Partition -DiskNumber $n -UseMaximumSize -GptType $gpt[$type] }
    else { Disque $f 'create partition primary id=af' | Out-Null; Start-Sleep 1; $p = Get-Partition -DiskNumber $n }      # New-Partition noterait : pas de lettre
    $k = $p.PartitionNumber; $v = "\Device\Harddisk$n\Partition$k"
    $avant = Lettre $n $k 3; Note "   avant : $avant"
    if ($avant -ne 'sans lettre') { Remove-PartitionAccessPath -DiskNumber $n -PartitionNumber $k -AccessPath "$avant\" }
    Voir "$nom : formatee" { [Fmt]::Faire($dll, $v, $fs, 'Neuf') } 0
    $null = Test-Path "\\?\GLOBALROOT$v\"                        # comme un programme qui regarde ce volume : il est monte ici
    $l = Lettre $n $k
    if ($avant -eq 'sans lettre') { Voir "$nom : recoit une lettre" { $l -match '^[A-Z]:$' }; if ($l -eq 'sans lettre') { Note "   $((Get-Item HKLM:\SYSTEM\CurrentControlSet\Services\apfshfsd\Trace -ErrorAction SilentlyContinue | ForEach-Object { $k0 = $_; $k0.Property | Sort-Object | ForEach-Object { "$_=$('{0:x}' -f $k0.GetValue($_))" } }) -join ' ')" } } else { Note "   lettre retiree avant le formatage : $l"; Voir "$nom : la lettre retiree ne revient pas seule" { $l } 'sans lettre' }
    $x = Get-Partition -DiskNumber $n -PartitionNumber $k; Voir "$nom : garde son type" { if ($style -eq 'GPT') { "$($x.GptType)" } else { "$($x.MbrType)" } } $(if ($style -eq 'GPT') { $gpt[$type] } else { '175' })
    if ($l -match '^[A-Z]:$') {
        Voir "$nom : le notre" { [Cle]::Infos("$l\") } "$($fs -replace ' .*') Neuf"
        Voir "$nom : ecriture" { Creer "$l\x.txt" } 'ecrit'
        Voir "$nom : formatee de nouveau" { [Fmt]::Faire($dll, "\??\$l", $fs, 'Encore') } 0; Voir "$nom : meme lettre" { [Cle]::Infos("$l\") } "$($fs -replace ' .*') Encore"
        Disque $f 'detach vdisk' | Out-Null; Start-Sleep 1; Disque $f 'attach vdisk' | Out-Null; $n = (Get-DiskImage "C:\essai\$f.vhdx").Number
        Voir "$nom : meme lettre apres rebranchement" { Lettre $n $k } $l
        Remove-PartitionAccessPath -DiskNumber $n -PartitionNumber $k -AccessPath "$l\"; $null = Test-Path "\\?\GLOBALROOT\Device\Harddisk$n\Partition$k\"
        Voir "$nom : lettre retiree, formatee, elle ne revient pas" { $r = [Fmt]::Faire($dll, "\Device\Harddisk$n\Partition$k", $fs, 'Sans'); $null = Test-Path "\\?\GLOBALROOT\Device\Harddisk$n\Partition$k\"; "$r $(Lettre $n $k 8)" } '0 sans lettre'
    }
    Disque $f 'detach vdisk' | Out-Null
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

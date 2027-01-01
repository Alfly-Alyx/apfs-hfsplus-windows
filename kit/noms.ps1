# Fichier a plusieurs noms rouvert depuis un de ses acces (nom vide), puis supprime ou renomme : ce nom-la change, jamais un autre. Nom ouvert depuis un
# acces au volume lui-meme. NTFS comme repere.
param([string]$Kit)
. "$Kit\commun.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
$source = [IO.File]::ReadAllText("$Kit\fuites-noyau.ps1"); $a = $source.IndexOf("`nAdd-Type @'") + 12; Add-Type $source.Substring($a, $source.IndexOf("`n'@", $a) - $a)
Add-Type @'
using System; using System.IO; using System.Text; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class No {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern SafeFileHandle ReOpenFile(SafeFileHandle h, uint a, uint s, uint f);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateHardLink(string n, string v, IntPtr a);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetFileInformationByHandle(SafeFileHandle h, int c, byte[] b, int n);
    [StructLayout(LayoutKind.Sequential)] struct Us { public ushort L, M; public IntPtr B; }
    [StructLayout(LayoutKind.Sequential)] struct Oa { public int L; public IntPtr R, N; public uint A; public IntPtr S, Q; }
    [DllImport("ntdll")] static extern uint NtOpenFile(out IntPtr h, uint a, ref Oa o, long[] io, uint s, uint f);
    [DllImport("ntdll")] static extern uint NtClose(IntPtr h);
    static string Err() { return "erreur " + Marshal.GetLastWin32Error(); }
    static SafeFileHandle Ouvrir(string n) { return CreateFile(n, 0x80010000u, 7, IntPtr.Zero, 3, 0, IntPtr.Zero); }
    static string Lu(string f) { return File.Exists(f) ? File.ReadAllText(f) : "-"; }
    /* A\x et B\x : le meme fichier, ouvert d'abord par A. quoi 0 : effacer par un acces rouvert depuis B ; 1 : le renommer B\neuf ; 2 : effacer, apres avoir mis un autre fichier a la place de A\x. */
    public static string Essai(string d, int quoi) {
        string a = d + "\\A" + quoi, b = d + "\\B" + quoi; Directory.CreateDirectory(a); Directory.CreateDirectory(b); File.WriteAllText(a + "\\x", "commun");
        if (!CreateHardLink(b + "\\x", a + "\\x", IntPtr.Zero)) return "lien, " + Err();
        string r = "fait";
        using (var h0 = Ouvrir(a + "\\x")) using (var h = Ouvrir(b + "\\x")) {
            if (h0.IsInvalid || h.IsInvalid) return "ouverture, " + Err();
            if (quoi == 2) { File.Move(a + "\\x", a + "\\z"); File.WriteAllText(a + "\\x", "autre"); }
            using (var k = ReOpenFile(h, 0x80010000u, 7, quoi == 1 ? 0u : 0x04000000u)) {
                if (k.IsInvalid) r = "rouvrir, " + Err();
                else if (quoi == 1) { var n = Encoding.Unicode.GetBytes(b + "\\neuf"); var o = new byte[24 + n.Length]; BitConverter.GetBytes(n.Length).CopyTo(o, 16); n.CopyTo(o, 20); if (!SetFileInformationByHandle(k, 3, o, o.Length)) r = "renommer, " + Err(); }
            }
        }
        return r + " A\\x=" + Lu(a + "\\x") + " A\\z=" + Lu(a + "\\z") + " B\\x=" + Lu(b + "\\x") + " B\\neuf=" + Lu(b + "\\neuf");
    }
    /* Un nom cherche depuis un acces au volume. */
    public static string Volume(string l, string nom) {
        using (var h = CreateFile(@"\\.\" + l, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) return "volume, " + Err();
            var u = new Us { L = (ushort)(nom.Length * 2), M = (ushort)(nom.Length * 2), B = Marshal.StringToHGlobalUni(nom) }; IntPtr p = Marshal.AllocHGlobal(16), x; Marshal.StructureToPtr(u, p, false);
            var o = new Oa { L = 48, R = h.DangerousGetHandle(), N = p, A = 0x40 }; uint s = NtOpenFile(out x, 0x100080u, ref o, new long[2], 7, 0x20); if (s == 0) NtClose(x); return s == 0 ? "ouvert" : "refuse";
        }
    }
}
'@
. Poser
$dll = "$env:ProgramFiles\ApfsHfs\apfshfs-format.dll"
@('create vdisk file=C:\essai\n.vhdx maximum=420 type=expandable', 'attach vdisk') + ('N', 'P', 'Q', 'S' | ForEach-Object { 'create partition primary size=100'; "assign letter=$_" }) | Set-Content C:\essai\d.txt -Encoding ascii
diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 2; Format-Volume -DriveLetter N -FileSystem NTFS -Confirm:$false | Out-Null
$formats = @('N', 'NTFS'), @('P', 'APFS'), @('Q', 'HFS+ journaled'), @('S', 'HFS+')
foreach ($c in $formats[1..3]) { Voir "$($c[1]) formate" { [Fu]::Formater($dll, "\??\$($c[0]):", $c[1]) } 0 }
foreach ($c in $formats) {
    $l, $f = $c
    Voir "$f : efface par l'acces rouvert" { [No]::Essai("${l}:", 0) } 'fait A\x=commun A\z=- B\x=- B\neuf=-'
    Voir "$f : renomme par l'acces rouvert" { [No]::Essai("${l}:", 1) } 'fait A\x=commun A\z=- B\x=- B\neuf=commun'
    Voir "$f : efface, un autre fichier porte le premier nom" { [No]::Essai("${l}:", 2) } 'fait A\x=autre A\z=commun B\x=- B\neuf=-'
    Note "   $f : depuis le volume, 'A0' : $([No]::Volume("${l}:", 'A0')) ; '\A0' : $([No]::Volume("${l}:", '\A0')) ; nom vide : $([No]::Volume("${l}:", ''))"
}
Disque 'n' 'detach vdisk' | Out-Null; Start-Sleep 1; Disque 'n' 'attach vdisk' | Out-Null; Start-Sleep 3
foreach ($c in $formats) { $d = "$($c[0]):"; Voir "$($c[1]) : relu" { "$([IO.File]::ReadAllText("$d\A0\x")) $([IO.File]::ReadAllText("$d\B1\neuf")) $([IO.File]::ReadAllText("$d\A2\x")) $(Test-Path "$d\B0\x")" } 'commun commun autre False' }
foreach ($c in $formats[1..3]) { Lancer "$Kit\apfshfs-disk.exe" "$($c[0]): /C"; Voir "$($c[1]) : volume sain" { $script:code } 0 }
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

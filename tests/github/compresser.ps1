# Compresser depuis Windows, au format de macOS : commande compact, case de l'Explorateur, dossiers, fichiers modifies ensuite, disque debranche
# pendant la compression. APFS, HFS+, APFS a mot de passe. Les disques reviennent dans le journal, pour etre relus par macOS.
param([string]$Kit)
. "$Kit\commun.ps1"
. "$Kit\fenetres.ps1"
trap { Voir "erreur du script : $_ ($($_.InvocationInfo.ScriptLineNumber))" { $false }; continue }
Add-Type @'
using System; using System.IO; using System.IO.MemoryMappedFiles; using System.Text; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Pr {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
    [DllImport("kernel32", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern uint GetCompressedFileSize(string n, out uint haut);
    [DllImport("kernel32", SetLastError = true)] static extern bool GetVolumeInformation(string r, StringBuilder n, int nl, out uint serie, out uint max, out uint f, StringBuilder fs, int fl);
    public static bool Peut(string r) { uint s, m, f; return GetVolumeInformation(r, null, 0, out s, out m, out f, null, 0) && (f & 0x10) != 0; }
    public static long Place(string f) { uint h; uint b = GetCompressedFileSize(f, out h); return ((long)h << 32) + b; }
    public static bool Dit(string f) { return (File.GetAttributes(f) & FileAttributes.Compressed) != 0; }
    /* Vraiment compresse : dit l'etre, et prend moins de place. */
    public static bool Est(string f) { return Dit(f) && Place(f) < (new FileInfo(f).Length + 4095) / 4096 * 4096; }
    public static bool Attendre(string f, int s) { for (int i = 0; i < 4 * s; i++) { if (Est(f)) return true; Thread.Sleep(250); } return false; }
    static string Poser(SafeFileHandle h, ushort quoi) { int n; return DeviceIoControl(h, 0x9C040, BitConverter.GetBytes(quoi), 2, null, 0, out n, IntPtr.Zero) ? "fait" : "erreur " + Marshal.GetLastWin32Error(); }
    public static string Mettre(string f, ushort quoi) { using (var h = CreateFile(f, 0xC0000000, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) return h.IsInvalid ? "ouverture " + Marshal.GetLastWin32Error() : Poser(h, quoi); }
    public static string Lire(string f) { int n; var o = new byte[2]; using (var h = CreateFile(f, 0x80000000, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) return DeviceIoControl(h, 0x9003C, null, 0, o, 2, out n, IntPtr.Zero) ? o[0].ToString() : "erreur " + Marshal.GetLastWin32Error(); }
    /* Un journal : se compresse bien. */
    public static byte[] Texte(int n, int graine) {
        var r = new Random(graine); var s = new StringBuilder(n + 200); string[] m = { "ouverture", "lecture", "ecriture", "fermeture", "refus", "attente" };
        for (int i = 0; s.Length < n; i++) s.Append("2026-12-28 10:").Append((i / 60 % 60).ToString("00")).Append(':').Append((i % 60).ToString("00")).Append(' ').Append(m[r.Next(6)]).Append(" fichier ").Append(r.Next(100000)).Append(" octets ").Append(r.Next(1 << 20)).Append("\r\n");
        return Encoding.ASCII.GetBytes(s.ToString(0, n));
    }
    /* Une ouverture faite avant la compression ecrit apres elle, par le cache et sans lui. */
    public static string Avant(string f) {
        var attendu = File.ReadAllBytes(f); byte v = 65;
        using (var s = new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite, 1)) {
            s.Position = 100; s.WriteByte(v); attendu[100] = v; s.Flush();
            for (int t = 0; t < 6; t++) {
                string e = Mettre(f, 1); if (e != "fait") return e;
                if (Lire(f) != "2") return "pas compresse";
                int p = 7000 * (t + 1); v++; s.Position = p; s.WriteByte(v); s.Flush(); attendu[p] = v;
                s.Position = p; if (s.ReadByte() != v) return "relu faux";
            }
            s.SetLength(attendu.Length - 1000);
        }
        Array.Resize(ref attendu, attendu.Length - 1000);
        return Egal(f, attendu);
    }
    public static string Egal(string f, byte[] a) { var b = File.ReadAllBytes(f); if (a.Length != b.Length) return "taille " + b.Length; for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return "different a " + i; return "egal"; }
    public static string Projete(string f) {
        var a = File.ReadAllBytes(f);
        using (var m = MemoryMappedFile.CreateFromFile(File.Open(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite), null, 0, MemoryMappedFileAccess.ReadWrite, HandleInheritability.None, false)) using (var x = m.CreateViewAccessor()) {
            for (int t = 0; t < 5; t++) { for (int p = t; p < a.Length; p += 9973) { a[p] = (byte)(t + 48); x.Write(p, a[p]); } if (t == 2) x.Flush(); string e = Mettre(f, 2); if (e != "fait") return e; }
        }
        return Egal(f, a);
    }
    /* Projete en lecture pendant qu'il est compresse, puis decompresse. */
    public static string Lu(string f) {
        var a = File.ReadAllBytes(f);
        using (var m = MemoryMappedFile.CreateFromFile(File.Open(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite), null, 0, MemoryMappedFileAccess.Read, HandleInheritability.None, false)) using (var x = m.CreateViewAccessor(0, 0, MemoryMappedFileAccess.Read))
            for (int t = 0; t < 4; t++) { string e = Mettre(f, (ushort)(t % 2 == 0 ? 1 : 0)); if (e != "fait") return e; for (int p = 0; p < a.Length; p += 511) if (x.ReadByte(p) != a[p]) return "different a " + p; }
        return "egal";
    }
    /* Un fil ecrit, un autre compresse et decompresse, un troisieme lit : le contenu final est celui des ecritures. */
    public static string Ensemble(string f, int ms) {
        var a = File.ReadAllBytes(f); bool fin = false; string faute = ""; int c = 0, l = 0, w = 0;
        var t1 = new Thread(() => { for (int i = 0; !fin; i++) { string e = Mettre(f, (ushort)(i % 5 == 4 ? 0 : 1)); if (e == "fait") c++; else faute = e; } });
        var t2 = new Thread(() => { try { while (!fin) { var b = File.Open(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite); using (b) { var o = new byte[a.Length]; int n = 0, k; while (n < o.Length && (k = b.Read(o, n, o.Length - n)) > 0) n += k; if (n != a.Length) faute = "lu " + n; l++; } } } catch (Exception x) { faute = x.Message; } });
        t1.Start(); t2.Start(); var r = new Random(5); var d = DateTime.Now.AddMilliseconds(ms);
        try { while (DateTime.Now < d) { using (var s = File.Open(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite)) for (int k = 0; k < 20; k++) { int p = r.Next(a.Length); byte v = (byte)(65 + r.Next(26)); s.Position = p; s.WriteByte(v); a[p] = v; w++; } Thread.Sleep(r.Next(60)); } } catch (Exception x) { faute = x.Message; }
        fin = true; t1.Join(); t2.Join(); if (faute != "") return faute; if (c < 3 || l < 3) return "trop peu : " + c + " " + l + " " + w; return Egal(f, a);
    }
}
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
$cleVF = 'HKLM:\SOFTWARE\VolFormat\FileSystems'; $mdp = 'essai-seulement'
. Installer
function Nouveau($n, $lettre, $mo) { @("create vdisk file=C:\essai\$n.vhdx maximum=$mo type=expandable", 'attach vdisk', 'create partition primary', "assign letter=$lettre") | Set-Content C:\essai\d.txt -Encoding ascii; diskpart /s C:\essai\d.txt | Out-Null; Start-Sleep 1 }
function Formate($lettre, $fs) {
    if ($fs -eq 'APFSCRYPT') { $c = Formater "${lettre}: /fs:APFSCRYPT /q /v:Presse /y" @($mdp, $mdp); [Cle]::Ouvrir("${lettre}:\", $mdp) | Out-Null; return $c }
    [Fmt]::Faire((Get-ItemProperty "$cleVF\$fs").Library, "\??\${lettre}:", $fs, 'Presse')
}
function Rebrancher($n, $lettre, $fs) { Disque $n 'detach vdisk' | Out-Null; Start-Sleep 1; Disque $n 'attach vdisk' | Out-Null; for ($i = 0; $i -lt 40 -and -not (Test-Path "${lettre}:\"); $i++) { Start-Sleep -Milliseconds 250 }; if ($fs -eq 'APFSCRYPT') { [Cle]::Ouvrir("${lettre}:\", $mdp) | Out-Null } }
function Sain($lettre) { for ($t = 0; $t -lt 8; $t++) { Lancer "$Kit\apfshfs-disk.exe" "${lettre}: /C" | Out-Null; if ($script:sortie -notmatch 'in use by a program') { break }; Start-Sleep 2 }; $script:code }
function Compact($quoi) { $o = (compact.exe @quoi 2>&1 | Out-String) -replace "`0", '' -replace '\s+', ' '; $script:cc = $LASTEXITCODE; Note "   compact $quoi : code $script:cc : $($o.Substring([Math]::Max(0, $o.Length - 260)))"; $script:co = $o }

$sans = Get-Content "$Kit\sans.txt" -ErrorAction SilentlyContinue        # SANS="formats reparation" dans lancer.sh : parties deja reussies
$n = 0
foreach ($fs in $(if ("$sans" -match 'formats') { @() } else { 'APFS', 'HFS+', 'APFSCRYPT' })) {
    $n++; $v = "v$n"; $p = 'PQR'[$n - 1]; $r = "${p}:"; Note "== $fs"
    Nouveau $v $p 600; Voir 'formate' { Formate $p $fs } 0
    Voir 'le volume dit savoir compresser' { [Pr]::Peut("$r\") }
    $h = @{}; New-Item -ItemType Directory "$r\d", "$r\d\sous dossier" | Out-Null
    foreach ($t in @(@('vide', 0), @('petit', 100), @('un bloc', 4000), @('cinq', 5000), @('64k', 65536), @('64k1', 65537), @('sous dossier\300k', 300000), @("accent$([char]0xE9)", 90000), @('3m', 3000000))) { $f = "$r\d\$($t[0]).log"; [IO.File]::WriteAllBytes($f, [Pr]::Texte($t[1], $t[1])); $h[$f] = Hache $f }
    $f = "$r\d\hasard.bin"; [IO.File]::WriteAllBytes($f, (Octets 200000 9)); $h[$f] = Hache $f
    $f = "$r\d\grand.log"; [IO.File]::WriteAllBytes($f, [Pr]::Texte(40000000, 3)); $h[$f] = Hache $f
    $libre = (Get-PSDrive $p).Free
    Note '-- compact'
    Compact @('/c', '/i', "/s:$r\d", '*'); Voir 'compact /c' { $script:cc } 0
    Voir 'compact annonce un gain' { $script:co -match 'ratio is ([\d.,]+) to 1' -and [double]($Matches[1] -replace ',', '.') -gt 2 }
    foreach ($f in $h.Keys | Sort-Object) { $l = (Get-Item -LiteralPath $f).Length; Note "   $f : $l octets, $([Pr]::Place($f)) sur le disque, compresse $([Pr]::Dit($f))" }
    Voir 'tous marques' { @($h.Keys | Where-Object { -not [Pr]::Dit($_) }).Count } 0
    Voir 'compresses pour de vrai' { @($h.Keys | Where-Object { $_ -match 'cinq|64k|300k|accent|3m|grand' -and -not [Pr]::Est($_) }).Count } 0
    Voir 'place rendue' { ((Get-PSDrive $p).Free - $libre) -gt 20000000 }
    Voir 'contenu garde' { @($h.Keys | Where-Object { (Hache $_) -ne $h[$_] }).Count } 0
    Voir 'liste du dossier' { @([IO.DirectoryInfo]::new("$r\d").GetFiles() | Where-Object { $_.Attributes -band 2048 }).Count } 10
    Voir 'volume sain' { Sain $p } 0
    Rebrancher $v $p $fs
    Voir 'contenu garde apres rebranchement' { @($h.Keys | Where-Object { (Hache $_) -ne $h[$_] }).Count } 0
    Voir 'toujours compresses' { @($h.Keys | Where-Object { $_ -match 'cinq|64k|300k|accent|3m|grand' -and -not [Pr]::Est($_) }).Count } 0
    Compact @("$r\d\3m.log"); Voir 'compact affiche' { $script:co -match ' C 3m\.log' }
    Compact @('/u', "$r\d\cinq.log"); Voir 'compact /u' { "$script:cc $([Pr]::Dit("$r\d\cinq.log")) $((Hache "$r\d\cinq.log") -eq $h["$r\d\cinq.log"])" } '0 False True'

    Note '-- fichier modifie ensuite'
    $f = "$r\d\64k1.log"; [IO.File]::AppendAllText($f, 'ajout'); $a = [Pr]::Texte(65537, 65537) + [Text.Encoding]::ASCII.GetBytes('ajout')
    Voir 'petit : compresse de nouveau des sa fermeture' { [Pr]::Est($f) }; Voir 'son contenu' { [Pr]::Egal($f, $a) } 'egal'; $h[$f] = Hache $f
    $f = "$r\d\3m.log"; [IO.File]::AppendAllText($f, 'ajout'); $a = [Pr]::Texte(3000000, 3000000) + [Text.Encoding]::ASCII.GetBytes('ajout')
    Voir 'grand : dit compresse tout de suite' { [Pr]::Dit($f) }; Voir 'grand : l''est vraiment peu apres' { [Pr]::Attendre($f, 20) }; Voir 'son contenu' { [Pr]::Egal($f, $a) } 'egal'; $h[$f] = Hache $f
    Voir 'ouvert avant la compression, ecrit apres' { [Pr]::Avant("$r\d\sous dossier\300k.log") } 'egal'; $h["$r\d\sous dossier\300k.log"] = Hache "$r\d\sous dossier\300k.log"
    Voir 'projete en ecriture' { [Pr]::Projete("$r\d\accent$([char]0xE9).log") } 'egal'; $h["$r\d\accent$([char]0xE9).log"] = Hache "$r\d\accent$([char]0xE9).log"
    Voir 'projete : compresse apres' { [Pr]::Attendre("$r\d\accent$([char]0xE9).log", 25) }
    Voir 'projete en lecture' { [Pr]::Lu("$r\d\64k.log") } 'egal'
    Voir 'trois programmes a la fois' { [Pr]::Ensemble($f, 12000) } 'egal'; $h[$f] = Hache $f
    [IO.File]::WriteAllText("$r\d\petit.log", 'remplace'); $h["$r\d\petit.log"] = Hache "$r\d\petit.log"
    Rename-Item "$r\d\64k.log" "$r\d\nom.log"; $h["$r\d\nom.log"] = $h["$r\d\64k.log"]; $h.Remove("$r\d\64k.log"); Voir 'renomme' { (Hache "$r\d\nom.log") -eq $h["$r\d\nom.log"] }
    New-Item -ItemType HardLink "$r\d\lien.log" -Value "$r\d\64k1.log" | Out-Null; Compact @('/u', "$r\d\lien.log"); Compact @('/c', "$r\d\lien.log"); Voir 'lien physique' { "$([Pr]::Est("$r\d\64k1.log")) $((Hache "$r\d\lien.log") -eq $h["$r\d\64k1.log"])" } 'True True'

    Note '-- dossiers'
    New-Item -ItemType Directory "$r\auto" | Out-Null; Compact @('/c', "$r\auto"); Voir 'dossier marque' { [Pr]::Dit("$r\auto") }
    New-Item -ItemType Directory "$r\auto\dedans" | Out-Null; Voir 'sous-dossier marque' { [Pr]::Dit("$r\auto\dedans") }
    1..40 | ForEach-Object { [IO.File]::WriteAllBytes("$r\auto\dedans\$_.log", [Pr]::Texte(20000 * $_, $_)) }
    Voir 'nouveaux fichiers dits compresses' { @(1..40 | Where-Object { -not [Pr]::Dit("$r\auto\dedans\$_.log") }).Count } 0
    Voir 'nouveaux fichiers compresses' { @(1..40 | Where-Object { -not [Pr]::Attendre("$r\auto\dedans\$_.log", 20) }).Count } 0
    Voir 'leur contenu' { @(1..40 | Where-Object { [Pr]::Egal("$r\auto\dedans\$_.log", [Pr]::Texte(20000 * $_, $_)) -ne 'egal' }).Count } 0
    Rebrancher $v $p $fs; Voir 'dossiers encore marques' { "$([Pr]::Dit("$r\auto")) $([Pr]::Dit("$r\auto\dedans")) $([Pr]::Dit("$r\d"))" } 'True True False'
    Compact @('/u', "$r\auto"); Voir 'dossier demarque' { [Pr]::Dit("$r\auto") } 'False'
    Compact @('/c', "$r\"); Voir 'tout le lecteur marque' { [Pr]::Dit("$r\") }; Compact @('/u', "$r\"); Voir 'puis demarque' { [Pr]::Dit("$r\") } 'False'
    Voir 'volume sain' { Sain $p } 0

    Note '-- verrouiller pendant une compression en attente'
    [Pr]::Mettre("$r\auto\dedans", 1) | Out-Null; $f = "$r\auto\dedans\gros.log"; [IO.File]::WriteAllBytes($f, [Pr]::Texte(60000000, 4)); $h[$f] = Hache $f; Start-Sleep 4
    $m = [Diagnostics.Stopwatch]::StartNew(); $s = Sain $p; Voir 'verifie sans attendre la fin' { "$s $($m.Elapsed.TotalSeconds -lt 15)" } '0 True'
    Voir 'contenu' { (Hache $f) -eq $h[$f] }

    Note '-- disque debranche pendant la compression'
    $f = "$r\d\grand.log"
    foreach ($ms in 40, 150, 300, 600, 900, 1300, 1700, 2500) {
        Compact @('/u', "$f") | Out-Null; Write-VolumeCache $p -ErrorAction SilentlyContinue
        $c = Start-Process compact.exe "/c $f" -PassThru -WindowStyle Hidden; Start-Sleep -Milliseconds $ms
        Rebrancher $v $p $fs; if (-not $c.WaitForExit(20000)) { $c.Kill() }
        $bon = (Hache $f) -eq $h[$f]; Note "   apres $ms ms : contenu $bon, compresse $([Pr]::Est($f))"; Voir "debranche apres $ms ms" { $bon }
    }
    Voir 'volume sain' { Sain $p } 0
    Voir 'tout le contenu' { @($h.Keys | Where-Object { (Hache $_) -ne $h[$_] }).Count } 0

    Note '-- methodes de Windows'
    Compact @('/c', '/exe:lzx', "$r\d\cinq.log"); Note "   code $script:cc"; Voir 'contenu garde' { (Hache "$r\d\cinq.log") -eq $h["$r\d\cinq.log"] }
    Voir 'format inconnu' { [Pr]::Mettre("$r\d\cinq.log", 7) } 'erreur 87'
}

Note '== Explorateur'
if ("$sans" -match 'formats') { Nouveau 'v1' 'P' 600; Formate 'P' 'APFS' | Out-Null }
Add-Type 'using System; using System.Runtime.InteropServices; public static class Clic { [DllImport("user32")] static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l); [DllImport("user32")] static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l); public static bool Sur(int h) { return PostMessage((IntPtr)h, 0xF5, IntPtr.Zero, IntPtr.Zero); } public static int Cochee(int h) { return (int)SendMessage((IntPtr)h, 0xF0, IntPtr.Zero, IntPtr.Zero); } }'
$sh = New-Object -ComObject Shell.Application
function Trouver($h, $nom, $s = 8) { for ($i = 0; $i -lt 4 * $s; $i++) { try { $w = [Windows.Automation.AutomationElement]::FromHandle($h); $e = @($w.FindAll('Descendants', $tout) | Where-Object { $_.Current.Name -match $nom -and $_.Current.ClassName -eq 'Button' -and $_.Current.NativeWindowHandle }) | Select-Object -First 1; if ($e) { return $e } } catch {}; Start-Sleep -Milliseconds 250 } }
function Cliquer($e) { [Clic]::Sur($e.Current.NativeWindowHandle) | Out-Null; Start-Sleep 1 }
# Par les proprietes du fichier ou du dossier, comme une personne : Avance, la case, OK, OK. Rend l'etat de la case avant.
function Cocher($nom, $photo) {
    $sh.Namespace('P:\').ParseName($nom).InvokeVerb('properties'); $f1 = Fenetre; Start-Sleep 1; Cliquer (Trouver $f1 '^Advanced')
    $f2 = Fenetre; Note "   $(Dire $f2)"; $c = Trouver $f2 '^Compress contents'; $etat = [Clic]::Cochee($c.Current.NativeWindowHandle)
    if (-not $c.Current.IsEnabled) { return 'grisee' }
    Cliquer $c; if ($photo) { Photo $photo }; Cliquer (Trouver $f2 '^OK$'); Cliquer (Trouver $f1 '^OK$')
    $f3 = [Ecran]::Fenetre(); if ($f3 -ne 0) { Note "   $(Dire $f3)"; if ($photo) { Photo "$photo-2" }; Cliquer (Trouver $f3 '^OK$') }      # pour un dossier : tout son contenu, reponse proposee
    for ($i = 0; $i -lt 60 -and [Ecran]::Fenetre() -ne 0; $i++) { Start-Sleep -Milliseconds 500 }; Start-Sleep 1; $etat
}
New-Item -ItemType Directory 'P:\dossier' -ErrorAction SilentlyContinue | Out-Null; $x = @{}
foreach ($f in 'P:\case.log', 'P:\dossier\un.log', 'P:\dossier\deux.log') { [IO.File]::WriteAllBytes($f, [Pr]::Texte(500000, $f.Length)); $x[$f] = Hache $f }
function Etat($nom) { "$([Pr]::Est($nom)) $((Hache $nom) -eq $x[$nom])" }
Voir 'case vide, active, puis cochee' { Cocher 'case.log' 'case' } 0
Voir 'fichier compresse par l''Explorateur' { Etat 'P:\case.log' } 'True True'
Voir 'case trouvee cochee, puis videe' { Cocher 'case.log' } 1
Voir 'fichier decompresse par l''Explorateur' { "$([Pr]::Dit('P:\case.log')) $((Hache 'P:\case.log') -eq $x['P:\case.log'])" } 'False True'
Voir 'dossier : case vide, puis cochee' { Cocher 'dossier' 'dossier' } 0
Voir 'dossier marque et contenu compresse' { "$([Pr]::Dit('P:\dossier')) $(Etat 'P:\dossier\un.log') $(Etat 'P:\dossier\deux.log')" } 'True True True True True'
Photo 'apres'; Voir 'volume sain' { Sain 'P' } 0

Note '== HFS simple'
Nouveau 'v9' 'S' 60; Voir 'formate' { Formate 'S' 'HFS' } 0
Voir 'ne dit pas savoir compresser' { [Pr]::Peut('S:\') } 'False'
[IO.File]::WriteAllBytes('S:\a.log', [Pr]::Texte(50000, 1)); Compact @('/c', 'S:\a.log'); Voir 'refus' { [Pr]::Mettre('S:\a.log', 1) } 'erreur 1'
Disque 'v9' 'detach vdisk' | Out-Null

if ("$sans" -notmatch 'reparation') {
Note '== reparation de fichiers compresses abimes'
Add-Type @'
using System.IO;
public static class Somme { public static string De(string f) { uint a = 1, b = 0; long n = 0; foreach (byte c in File.ReadAllBytes(f)) { a = (a + c) % 65521; b = (b + a) % 65521; n++; } return n + " " + (b << 16 | a); } }
'@
tar -xf "$Kit\presse.tgz" -C C:\essai      # A : APFS, H : HFS+ ; chaque fichier a un degat different (abimer_compresse.c)
$deja = [IO.DriveInfo]::GetDrives().Name; Disque 'presse' 'attach vdisk' | Out-Null; Start-Sleep 5
$neufs = @([IO.DriveInfo]::GetDrives() | Where-Object { $_.Name -notin $deja }); Voir 'deux volumes abimes montes' { $neufs.Count } 2
foreach ($x in $neufs) {
    $r = $x.Name.Substring(0, 2); $q = if ($x.DriveFormat -like 'APFS*') { 'A' } else { 'H' }; Note "-- $r $($x.DriveFormat)"
    $prevus = Get-Content "C:\essai\$q.txt" | ForEach-Object { , ($_ -split ' ') } | Where-Object { $_[1] -ne '-1' }
    function Faux { @($prevus | Where-Object { $w = $_; try { $s = [Somme]::De("$r\$($w[0])") } catch { $s = 'illisible' }; $s -ne "$($w[1]) $($w[2])" } | ForEach-Object { $_[0] }) }
    $avant = Faux; Note "   avant : $($avant.Count) fichiers illisibles ou faux sur $($prevus.Count) : $avant"; Voir 'les degats se voient' { $avant.Count -gt 5 }
    [GC]::Collect(); [GC]::WaitForPendingFinalizers()
    Voir 'Windows est prevenu' { [Cle]::Sale($r) } '1'
    Lancer "$Kit\apfshfs-disk.exe" "$r /C"; Voir 'anomalies vues' { $script:code } 3
    Lancer "$Kit\apfshfs-disk.exe" "$r /F"; Voir 'anomalies corrigees' { $script:code } 1
    Lancer "$Kit\apfshfs-disk.exe" "$r /C"; Voir 'plus d anomalie' { $script:code } 0
    Voir 'contenu attendu partout' { "$(Faux)" } ''
    Voir 'plus rien a annoncer' { [Cle]::Sale($r) } '0'
    $f = "$r\$($prevus[0][0])"; $a = [IO.File]::ReadAllBytes($f); [IO.File]::AppendAllText($f, 'suite'); Voir 'un fichier repare s ecrit' { [Pr]::Egal($f, $a + [Text.Encoding]::ASCII.GetBytes('suite')) } 'egal'
}
Disque 'presse' 'detach vdisk' | Out-Null
}

Note '== disques pour macOS'
foreach ($i in 1, 2) {      # petits : le journal doit rester court
    $fs = 'APFS', 'HFS+' | Select-Object -Index ($i - 1); $p = 'TU'[$i - 1]
    Nouveau "mac$i" $p 40; Formate $p $fs | Out-Null; New-Item -ItemType Directory "${p}:\d" | Out-Null; [Pr]::Mettre("${p}:\d", 1) | Out-Null
    foreach ($t in 0, 1, 900, 3000, 4096, 5000, 20000, 65535, 65536, 65537, 131072, 300000, 2000001) { [IO.File]::WriteAllBytes("${p}:\d\$t.log", [Pr]::Texte($t, $t)) }
    [IO.File]::WriteAllBytes("${p}:\d\zeros.bin", [byte[]]::new(1500000)); [IO.File]::WriteAllBytes("${p}:\d\hasard.bin", (Octets 150000 5))
    $m = [byte[]]::new(400000); (Octets 100000 6).CopyTo($m, 70000); ([Pr]::Texte(200000, 8)).CopyTo($m, 180000); [IO.File]::WriteAllBytes("${p}:\d\melange.bin", $m)
    [IO.File]::AppendAllText("${p}:\d\300000.log", 'ajout'); Voir 'grands compresses' { "$([Pr]::Attendre("${p}:\d\2000001.log", 20)) $([Pr]::Attendre("${p}:\d\zeros.bin", 20)) $([Pr]::Attendre("${p}:\d\melange.bin", 20)) $([Pr]::Est("${p}:\d\300000.log"))" } 'True True True True'
    Get-ChildItem "${p}:\d" -File | Sort-Object Name | ForEach-Object { "$((Hache $_.FullName).ToLower())  ./d/$($_.Name)" } | Set-Content "C:\essai\mac$i.txt" -Encoding ascii
    Voir 'volume sain' { Sain $p } 0; Disque "mac$i" 'detach vdisk' | Out-Null
}
Note "ecrans bleus : $(@(Get-ChildItem C:\Windows\MEMORY.DMP, C:\Windows\Minidump -ErrorAction SilentlyContinue).Count)"
Set-Location C:\essai; tar -czf retour.tgz mac1.vhdx mac2.vhdx mac1.txt mac2.txt $(Get-ChildItem *.png | ForEach-Object Name)
'<<<DISQUE'; [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\essai\retour.tgz'), 'InsertLineBreaks'); 'DISQUE>>>'
Note "FIN : $script:rate echec(s)"
exit [Math]::Min($script:rate, 1)

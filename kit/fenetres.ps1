# Pour menu.ps1 et bitlocker.ps1 : voir, remplir et photographier les fenetres de Windows. Apres commun.ps1.
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Text; using System.Runtime.InteropServices;
public static class Ecran {
    delegate bool Vu(IntPtr h, IntPtr p);
    [DllImport("user32")] static extern bool EnumWindows(Vu f, IntPtr p);
    [DllImport("user32")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32")] public static extern bool IsWindow(IntPtr h);
    [DllImport("user32")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder b, int n);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder b, int n);
    /* La fenetre de mot de passe de Windows, ou un message. "System Properties" : la machine de GitHub l'ouvre d'elle-meme. */
    public static IntPtr Fenetre() {
        IntPtr r = IntPtr.Zero;
        EnumWindows((h, p) => {
            if (!IsWindowVisible(h)) return true;
            var c = new StringBuilder(200); GetClassName(h, c, 200); var t = new StringBuilder(200); GetWindowText(h, t, 200);
            if (c.ToString() == "Credential Dialog Xaml Host" || (c.ToString() == "#32770" && t.ToString() != "System Properties")) { r = h; return false; }
            return true;
        }, IntPtr.Zero);
        return r;
    }
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern int FormatMessage(uint f, IntPtr s, uint id, uint l, StringBuilder b, int n, IntPtr a);
    public static string Texte(uint id) { var b = new StringBuilder(600); FormatMessage(0x1200, IntPtr.Zero, id, 0, b, 600, IntPtr.Zero); return b.ToString().Trim(); }
}
'@
$tout = [Windows.Automation.Condition]::TrueCondition
function Photo($nom) {      # rendue dans le journal
    $r = [Windows.Forms.Screen]::PrimaryScreen.Bounds; $b = New-Object Drawing.Bitmap $r.Width, $r.Height; $g = [Drawing.Graphics]::FromImage($b)
    $g.CopyFromScreen(0, 0, 0, 0, $b.Size); $b.Save("C:\essai\$nom.png", [Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $b.Dispose()
}
function Fenetre($s = 15) { for ($i = 0; $i -lt 4 * $s; $i++) { $h = [Ecran]::Fenetre(); if ($h -ne 0) { return $h }; Start-Sleep -Milliseconds 250 }; [IntPtr]::Zero }
function Partie($h) { for ($i = 0; $i -lt 20 -and [Ecran]::Fenetre() -eq $h; $i++) { Start-Sleep -Milliseconds 250 } }
function Dire($h) {
    try { $w = [Windows.Automation.AutomationElement]::FromHandle($h); "$($w.Current.ClassName) : $($w.Current.Name) | $(@($w.FindAll('Descendants', $tout) | ForEach-Object { $_.Current.Name } | Where-Object { $_ }) -join ' | ')" -replace '\s+', ' ' }
    catch { "illisible : $($_.Exception.Message)" }
}
function Touche($h, $quoi) { [Ecran]::SetForegroundWindow($h) | Out-Null; Start-Sleep -Milliseconds 300; [Windows.Forms.SendKeys]::SendWait($quoi) }
# Tape un mot de passe et valide, au clavier : la fenetre place d'elle-meme le curseur. Rend ce qu'elle montrait.
function Saisir($mot, $photo) {
    $h = Fenetre; if ($h -eq 0) { return 'pas de fenetre' }
    Start-Sleep 1; if ($photo) { Photo $photo }
    $t = Dire $h; Touche $h $mot; Start-Sleep -Milliseconds 300; [Windows.Forms.SendKeys]::SendWait('{ENTER}'); Partie $h; $t
}
function Formater($arg, $mots) {
    $o = 'C:\essai\f.txt'
    $p = Start-Process cmd.exe "/c format.com $arg < C:\essai\oui.txt > $o 2>&1" -PassThru; $null = $p.Handle; $k = 0
    foreach ($m in $mots) { $k++; Note "   $(Saisir $m "format$k")" }
    if (-not $p.WaitForExit(90000)) { Photo 'bloque'; Note "   bloque : $(Get-Content $o -Raw)"; taskkill /t /f /pid $p.Id | Out-Null; return 'trop long' }
    Note "   $((Get-Content $o -Raw) -replace '\s+', ' ')"; $p.ExitCode
}
"Y`r`nY`r`nY`r`n" | Set-Content C:\essai\oui.txt -Encoding ascii

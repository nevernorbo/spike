# Installs Spike the way a user does, checks that it is there and running, and removes it again.
$ErrorActionPreference = 'Stop'
$keys = New-Object -ComObject WScript.Shell
$app = "$env:LOCALAPPDATA\Programs\Spike\spike.exe"
$link = "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\Spike.lnk"
$listed = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Spike'

function Picture($name) {
    Add-Type -AssemblyName System.Windows.Forms, System.Drawing
    $b = [Windows.Forms.Screen]::PrimaryScreen.Bounds
    $p = New-Object Drawing.Bitmap $b.Width, $b.Height
    [Drawing.Graphics]::FromImage($p).CopyFromScreen(0, 0, 0, 0, $p.Size)
    $p.Save("$pwd\dist\$name.png")
}
# Answers the question with Yes, which is the button Enter presses.
function Agree($process, $name) {
    for ($i = 0; $i -lt 40 -and -not $process.MainWindowHandle; $i++) { Start-Sleep -Milliseconds 250; $process.Refresh() }
    if (-not $process.MainWindowHandle) { throw "$name asked nothing" }
    Start-Sleep 1
    Picture $name
    [void]$keys.AppActivate($process.Id)
    $keys.SendKeys('{ENTER}')
    if (-not $process.WaitForExit(20000)) { throw "$name does not end" }
    if ($process.ExitCode) { throw "$name failed: $($process.ExitCode)" }
}

Agree (Start-Process dist\spike-setup.exe -PassThru) 'install'
Start-Sleep 2
foreach ($f in $app, $link, $listed) { if (-not (Test-Path $f)) { throw "$f is missing" } }
if (-not (Get-Process spike | Where-Object Path -eq $app)) { throw 'Spike is not running' }
Agree (Start-Process $app uninstall -PassThru) 'uninstall'
Start-Sleep 5
foreach ($f in $app, $link, $listed) { if (Test-Path $f) { throw "$f is still there" } }
if (Get-Process spike -ErrorAction Ignore) { throw 'Spike is still running' }
'Installed, ran and removed.'

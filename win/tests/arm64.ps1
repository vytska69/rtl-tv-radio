# Tries the ARM64 build on a Windows 11 ARM64 machine: silent install with the USB driver, start, a walk through the window
# the way a screen reader sees it, playback of test streams, the portable exe, uninstall. Needs administrator rights.
param([string]$Dist = 'dist', [string]$Tests = 't', [string]$Result = 'result')
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Result | Out-Null
$failed = @()
function Check($what, $ok) { if ($ok) { "OK    $what" } else { "FAIL  $what"; $script:failed += $what } }
function Machine($f) { $b = [IO.File]::ReadAllBytes($f); [BitConverter]::ToUInt16($b, [BitConverter]::ToInt32($b, 0x3c) + 4) }

Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Windows.Forms, System.Drawing
$A = [System.Windows.Automation.AutomationElement]
function Window($p) {
    for ($i = 0; $i -lt 60; $i++) {
        Start-Sleep 1
        if ($p.HasExited) { return $null }
        $c = New-Object System.Windows.Automation.PropertyCondition($A::ProcessIdProperty, $p.Id)
        $w = $A::RootElement.FindFirst('Children', $c)
        if ($w) { return $w }
    }
}
function Names($w) {
    foreach ($e in $w.FindAll('Descendants', [System.Windows.Automation.Condition]::TrueCondition)) {
        '{0}: {1}' -f $e.Current.ControlType.ProgrammaticName.Replace('ControlType.', ''), $e.Current.Name
    }
}
function Shot($name) {
    $b = [System.Windows.Forms.SystemInformation]::VirtualScreen
    $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    [System.Drawing.Graphics]::FromImage($bmp).CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size)
    $bmp.Save((Join-Path (Resolve-Path $Result) $name))
}
# starts an exe, returns what a screen reader finds in its window
function TryApp($exe, $label) {
    $p = Start-Process $exe -PassThru
    $w = Window $p
    Check "$label starts and shows its window" ($null -ne $w)
    if (!$w) { return }
    Start-Sleep 12
    $n = @(Names $w)
    $n | Set-Content -Encoding UTF8 (Join-Path $Result "$label-window.txt")
    Shot "$label.png"
    $n | ForEach-Object { "      $_" }
    Check "$label says that there is no receiver and offers the driver" (($n -match '^Button: Install driver').Count -gt 0)
    Check "$label is still running" (!$p.HasExited)
    Check "$label loads the engine as ARM64" (($p.Modules | Where-Object ModuleName -eq 'rtltvcore.dll') -ne $null)
    Stop-Process $p -Force
    Start-Sleep 2
}

"Windows: $([Environment]::OSVersion.Version), processor $env:PROCESSOR_ARCHITECTURE"
$setup = Get-ChildItem $Dist -Filter 'RTL-TV-Setup-*-arm64.exe' | Select-Object -First 1
$portable = Get-ChildItem $Dist -Filter 'RTL-TV-*-portable-arm64.exe' | Select-Object -First 1

# a new computer has no Visual C++ runtime, this test machine does: hide it
foreach ($f in Get-ChildItem "$env:SystemRoot\System32\*" -Include 'vcruntime140*.dll', 'msvcp140*.dll', 'concrt140.dll') {
    takeown /f $f.FullName /a | Out-Null
    icacls $f.FullName /grant '*S-1-5-32-544:F' | Out-Null
    Rename-Item $f.FullName "$($f.Name).hidden"
}
Check 'no Visual C++ runtime on this machine' (!(Test-Path "$env:SystemRoot\System32\vcruntime140.dll"))

'--- installer'
$p = Start-Process $setup.FullName '/S' -PassThru -Wait
Check "installer exit code $($p.ExitCode)" ($p.ExitCode -eq 0)
$dir = Join-Path $env:ProgramW6432 'RTL TV'
Check "installed in $dir" (Test-Path "$dir\RTLTV.exe")
Check 'no UsbDk (there is none for ARM64)' (!(Test-Path "$dir\driver\UsbDk*"))
$natives = @(Get-ChildItem "$dir\*.dll" | Where-Object Name -match '^(rtltvcore|libusb|av|sw|coreclr|wpfgfx)') + (Get-Item "$dir\RTLTV.exe")
$natives | ForEach-Object { '      {0}: {1:x}' -f $_.Name, (Machine $_.FullName) }
Check 'the programs and libraries are ARM64' (($natives.Count -ge 9) -and !($natives | Where-Object { (Machine $_.FullName) -ne 0xaa64 }))

'--- USB driver'
Copy-Item "$dir\driver\setup-driver.log" $Result -ErrorAction SilentlyContinue
$log = Get-Content "$dir\driver\setup-driver.log" -ErrorAction SilentlyContinue
$log | ForEach-Object { "      $_" }
$drv = (pnputil /enum-drivers) -join "`n" -split "`n`n" | Where-Object { $_ -match 'usb_device\.inf' }
$drv
Check 'WinUSB for both receivers, TV and infrared part, is in the driver store' (@($drv).Count -ge 4)

'--- app'
TryApp "$dir\RTLTV.exe" 'installed'
Get-ChildItem "$env:LOCALAPPDATA\RTL*", "$env:APPDATA\RTL*" -Recurse -Filter '*.log*' -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName; Get-Content $_.FullName }
Get-ChildItem "$env:LOCALAPPDATA\RTL*", "$env:APPDATA\RTL*" -Recurse -Filter 'log.txt' -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName; Get-Content $_.FullName }

'--- playback'
foreach ($ts in 'h264', 'mpeg2') {
    & "$Tests\playtest.exe" $dir "$Tests\$ts.ts" 12
    Check "plays $ts" ($LASTEXITCODE -eq 0)
}

'--- portable exe'
TryApp $portable.FullName 'portable'

'--- uninstall'
Start-Process "$dir\Uninstall.exe" '/S' -Wait
for ($i = 0; $i -lt 30 -and (Test-Path "$dir\RTLTV.exe"); $i++) { Start-Sleep 1 }
Check 'uninstalls' (!(Test-Path "$dir\RTLTV.exe"))

if ($failed) { "`n$($failed.Count) FAILED:"; $failed; exit 1 }
"`nAll checks passed"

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

# makes device nodes for pretend receivers (compiled here: the compiler needs the runtime that is hidden below)
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class FakeUsb {
    [StructLayout(LayoutKind.Sequential)] struct DevInfo { public int size; public Guid cls; public uint inst; public IntPtr r; }
    [DllImport("setupapi.dll", SetLastError = true)] static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid c, IntPtr w);
    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool SetupDiCreateDeviceInfoW(IntPtr s, string name, ref Guid c, string desc, IntPtr w, uint flags, ref DevInfo d);
    [DllImport("setupapi.dll", SetLastError = true)] static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr s, ref DevInfo d, uint prop, byte[] b, int n);
    [DllImport("setupapi.dll", SetLastError = true)] static extern bool SetupDiCallClassInstaller(uint f, IntPtr s, ref DevInfo d);
    static void Ok(bool r) { if (!r) throw new System.ComponentModel.Win32Exception(); }
    public static void Add(string hwid) {
        var c = new Guid("88bae032-5a81-49f0-bc3d-a4ff138216d6");
        var s = SetupDiCreateDeviceInfoList(ref c, IntPtr.Zero);
        var d = new DevInfo(); d.size = Marshal.SizeOf(typeof(DevInfo));
        Ok(SetupDiCreateDeviceInfoW(s, "RTLTEST", ref c, "pretend receiver", IntPtr.Zero, 1, ref d));
        var b = Encoding.Unicode.GetBytes(hwid + "\0\0");
        Ok(SetupDiSetDeviceRegistryPropertyW(s, ref d, 1, b, b.Length));
        Ok(SetupDiCallClassInstaller(0x19, s, ref d));
    }
}
'@

# a new computer has no Visual C++ runtime, this test machine does: hide it
foreach ($f in Get-ChildItem "$env:SystemRoot\System32\*" -Include 'vcruntime140*.dll', 'msvcp140*.dll', 'concrt140.dll') {
    takeown /f $f.FullName /a | Out-Null
    icacls $f.FullName /grant '*S-1-5-32-544:F' | Out-Null
    Rename-Item $f.FullName "$($f.Name).hidden"
}
Check 'no Visual C++ runtime on this machine' (!(Test-Path "$env:SystemRoot\System32\vcruntime140.dll"))

"--- pretend receivers"
# device nodes with the identifiers of a receiver; there is no USB behind them, so the driver cannot start,
# but Windows must choose our driver for them exactly as for a real receiver
$fake = 'USB\VID_0BDA&PID_2838&MI_00', 'USB\VID_0BDA&PID_2838&MI_01', 'USB\VID_0BDA&PID_2832&MI_00', 'USB\VID_15F4&PID_0131&MI_00'
$whole = 'USB\VID_0BDA&PID_2838' # the receiver as a whole: must stay with Windows, which splits it into the parts above
$fake + $whole | ForEach-Object { [FakeUsb]::Add($_) }

'--- installer'
$t = Get-Date
$p = Start-Process $setup.FullName '/S' -PassThru -Wait
Check "installer exit code $($p.ExitCode) after $([int]((Get-Date) - $t).TotalSeconds) s" ($p.ExitCode -eq 0)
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
$drv = (pnputil /enum-drivers) -join "`n" -split "`n`n" | Where-Object { $_ -match 'rtl-sdr\.inf' }
$drv
Check 'the WinUSB package is in the driver store' (@($drv).Count -ge 1)
$dev = @(Get-CimInstance Win32_PnPEntity | Where-Object DeviceID -like 'ROOT\RTLTEST\*')
$dev | ForEach-Object { "      $($_.HardwareID): $($_.Name), service $($_.Service), code $($_.ConfigManagerErrorCode)" }
Check 'WinUSB does not take the receiver as a whole' (!($dev | Where-Object { $_.HardwareID -contains $whole -and $_.Service }))
$dev = @($dev | Where-Object { $_.HardwareID -notcontains $whole })
Check 'Windows gives WinUSB to all pretend receivers' (($dev.Count -eq $fake.Count) -and !($dev | Where-Object { $_.Service -ne 'WinUSB' -or $_.Name -notlike 'RTL-SDR*' }))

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

# Tests that RevereSetup.iss keeps a cloud plugin the user installed, and removes one they didn't.
#
# It compiles the real RevereSetup.iss around stub programs, and a stand-in for the plugin's own installer
# (standin_plugin.iss), then installs and uninstalls them for real. So it runs only on a throwaway GitHub Actions
# machine: anywhere else it would replace the Revere that's installed.
#
# Not tested: that the plugin loads when Revere starts. Nothing here is a working Revere.
param(
    [Parameter(Mandatory)] [string]$Script,        # RevereSetup.iss, the one under test
    [Parameter(Mandatory)] [string]$BeforeScript,  # RevereSetup.iss from before the fix: must fail to keep the plugin
    [Parameter(Mandatory)] [string]$Icon,
    [string]$Iscc = 'C:\Program Files (x86)\Inno Setup 6\ISCC.exe'
)
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') {
    throw 'This installs and uninstalls Revere: it runs only on a GitHub-hosted runner.'
}

$work = Join-Path $env:RUNNER_TEMP 'installer_test'
$stage = Join-Path $work 'stage'
New-Item -ItemType Directory -Force $stage | Out-Null
$app = Join-Path $env:ProgramFiles 'Revere Surveillance'
$plugin = Join-Path $app 'system_plugins\revere_cloud_system_plugin.dll'
$revereEntry = '{E058B1D9-80B0-4A89-A2D9-EF5FF18750A8}_is1'
$pluginEntry = '{2CC64416-8464-4EB0-849D-67662A8BB5C0}}_is1'   # two closing braces, as Inno Setup writes it

# --- Build -----------------------------------------------------------------------------------------------------

# A program that does nothing and succeeds, for revere.exe (setup runs "revere.exe --quit"), vision.exe and the VC++
# runtime's installer.
$stub = Join-Path $stage 'revere.exe'
Add-Type -TypeDefinition 'static class Stub { static int Main() { return 0; } }' -OutputAssembly $stub -OutputType ConsoleApplication
Copy-Item $stub (Join-Path $stage 'vision.exe')
Copy-Item $stub (Join-Path $stage 'vc_redist_stub.exe')
Copy-Item $Icon (Join-Path $stage 'R.ico')
Set-Content (Join-Path $stage 'standin.dll') 'stand-in plugin' -Encoding Ascii

# build_installers.py generates this from the real staged files' imports; the stubs have none.
$components = Join-Path $work 'components.iss'
Set-Content $components -Encoding Ascii -Value @(
    '[Files]'
    'Source: "{#StagingDir}\revere.exe"; DestDir: "{app}"; Components: revere; Flags: ignoreversion'
    'Source: "{#StagingDir}\vision.exe"; DestDir: "{app}"; Components: vision; Flags: ignoreversion'
    'Source: "{#StagingDir}\R.ico"; DestDir: "{app}"; Flags: ignoreversion'
)

function Build-Installer([string]$Iss, [string]$Name) {
    & $Iscc /Qp "/O$work" "/F$Name" "/DStagingDir=$stage" "/DVCRedistPath=$stage\vc_redist_stub.exe" `
        "/DComponentsInclude=$components" "/DMyAppVersion=$Name" $Iss | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$Iss didn't compile (exit $LASTEXITCODE)" }
    Join-Path $work "$Name.exe"
}

# --- Install and uninstall --------------------------------------------------------------------------------------

function Get-UninstallCommand([string]$Entry) {
    $root = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')
    $key = $root.OpenSubKey("Software\Microsoft\Windows\CurrentVersion\Uninstall\$Entry")
    if ($key) { $key.GetValue('UninstallString').Trim('"'); $key.Close() }
    $root.Close()
}

function Invoke-Setup([string]$Exe, [string]$Entry) {
    $log = "$Exe.log"
    $p = Start-Process $Exe -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$log`"" -Wait -PassThru
    if ($p.ExitCode -ne 0 -or -not (Get-UninstallCommand $Entry)) {
        Get-Content $log -ErrorAction SilentlyContinue | Out-Host
        throw "$(Split-Path $Exe -Leaf) didn't install: exit $($p.ExitCode), uninstall entry $Entry found: $([bool](Get-UninstallCommand $Entry))"
    }
}

function Uninstall-Entry([string]$Entry) {
    $exe = Get-UninstallCommand $Entry
    if (-not $exe) { return }
    Start-Process $exe -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART' -Wait
    # The uninstaller finishes in a copy of itself.
    for ($i = 0; $i -lt 60 -and ((Get-UninstallCommand $Entry) -or (Test-Path $exe)); $i++) { Start-Sleep -Milliseconds 500 }
    if (Get-UninstallCommand $Entry) { throw "$Entry is still there after its uninstaller ran" }
}

function Reset-Machine {
    Uninstall-Entry $pluginEntry
    Uninstall-Entry $revereEntry
    if (Test-Path $app) { Remove-Item $app -Recurse -Force }
}

$script:failed = 0
function Assert-Plugin([bool]$Expected, [string]$What) {
    $there = Test-Path $plugin
    $ok = $there -eq $Expected
    if (-not $ok) { $script:failed++ }
    Write-Host ("[{0}] {1}: the plugin is {2}" -f $(if ($ok) { 'P' } else { 'F' }), $What, $(if ($there) { 'there' } else { 'not there' }))
}

# --- The tests ---------------------------------------------------------------------------------------------------

$revere = Build-Installer $Script 'revere_now'
$before = Build-Installer $BeforeScript 'revere_before'
$standin = Build-Installer (Join-Path $PSScriptRoot 'standin_plugin.iss') 'standin'

Reset-Machine
Invoke-Setup $before $revereEntry
Invoke-Setup $standin $pluginEntry
Assert-Plugin $true 'before the fix: Revere, then the plugin'
Invoke-Setup $before $revereEntry
Assert-Plugin $false 'before the fix: Revere again removes it (the bug, so this test can see it)'

Reset-Machine
Invoke-Setup $revere $revereEntry
Assert-Plugin $false 'Revere alone'
Invoke-Setup $standin $pluginEntry
Assert-Plugin $true 'Revere, then the plugin'
Invoke-Setup $revere $revereEntry
Assert-Plugin $true 'Revere again, as an update'

Uninstall-Entry $pluginEntry
Assert-Plugin $false 'the plugin uninstalled'
Invoke-Setup $revere $revereEntry
Assert-Plugin $false 'Revere again after that'

# A copy the user didn't install (an earlier Revere installer bundled it) has no uninstall entry: still removed.
New-Item -ItemType Directory -Force (Split-Path $plugin) | Out-Null
Copy-Item (Join-Path $stage 'standin.dll') $plugin
Invoke-Setup $revere $revereEntry
Assert-Plugin $false 'Revere over a bundled copy'

Reset-Machine
if ($script:failed) { throw "$($script:failed) check(s) failed" }
Write-Host 'All checks passed. Not tested: the plugin loading when Revere starts.'

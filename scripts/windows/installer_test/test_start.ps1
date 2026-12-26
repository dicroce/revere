# Tests that Revere starts on a computer whose only Visual C++ runtime is the one Revere's installer brings.
#
# GitHub's machines already have a runtime, so it's removed first. The real installer then has to bring one, and the
# real Revere has to answer on its page with it. At the end the runtime is removed again, and Revere must not start:
# if it did, it would have found a runtime in a place this test doesn't look at.
#
# It removes files that other programs use, so it runs only on a throwaway GitHub Actions machine.
param(
    [Parameter(Mandatory)] [string]$Installer   # revere-v...-windows-app-setup.exe
)
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') {
    throw 'This removes the Visual C++ runtime and installs Revere: it runs only on a GitHub-hosted runner.'
}

$app = Join-Path $env:ProgramFiles 'Revere Surveillance'
$system = [Environment]::SystemDirectory
$page = 'http://127.0.0.1:8088/'
# The runtime's files. Not the debug ones (msvcp140d.dll): no release program loads them.
$runtimeName = '^(msvcp140(_1|_2|_atomic_wait|_codecvt_ids)?|vcruntime140(_1|_threads)?|(concrt|vccorlib|vcomp|vcamp)140)\.dll$'

# --- The runtime -------------------------------------------------------------------------------------------------

function Get-RuntimeFiles {
    Get-ChildItem $system, $env:windir -File | Where-Object Name -Match $runtimeName
}

# Its entries in Windows' installed apps: the setup's own, and the packages it consists of.
function Get-RuntimeEntries {
    foreach ($view in 'Registry64', 'Registry32') {
        $root = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', $view)
        $list = $root.OpenSubKey('SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall')
        foreach ($id in $list.GetSubKeyNames()) {
            $key = $list.OpenSubKey($id)
            $name = [string]$key.GetValue('DisplayName')
            $version = [string]$key.GetValue('DisplayVersion')
            if ($name -match 'Visual C\+\+' -and $name -match 'x64' -and $name -notmatch 'Debug' -and $version -like '14.*') {
                [pscustomobject]@{
                    Id = $id; Name = $name; Version = $version
                    IsPackage = $key.GetValue('WindowsInstaller') -eq 1
                    Uninstall = [string]$key.GetValue('QuietUninstallString')
                }
            }
            $key.Close()
        }
        $root.Close()
    }
}

# Writes what is there, and returns how many files and entries that is.
function Show-Runtime([string]$When) {
    $files = @(Get-RuntimeFiles)
    $entries = @(Get-RuntimeEntries)
    Write-Host "Visual C++ runtime (x64), $($When):"
    foreach ($f in $files) { Write-Host "  $($f.FullName)  $($f.VersionInfo.FileVersionRaw)" }
    foreach ($e in $entries) { Write-Host "  installed: $($e.Name)  $($e.Version)" }
    if ($files.Count + $entries.Count -eq 0) { Write-Host '  none' }
    $files.Count + $entries.Count
}

function Remove-Runtime {
    # The setup's own entry first, then packages that something else installed, such as Visual Studio.
    foreach ($e in @(Get-RuntimeEntries | Where-Object { -not $_.IsPackage })) {
        if ($e.Uninstall -notmatch '^"([^"]+)"\s*(.*)$') { throw "can't read how to remove $($e.Name): $($e.Uninstall)" }
        $p = Start-Process $Matches[1] -ArgumentList "$($Matches[2]) /norestart" -Wait -PassThru
        Write-Host "Removed $($e.Name): exit $($p.ExitCode)"
    }
    foreach ($e in @(Get-RuntimeEntries | Where-Object IsPackage)) {
        $p = Start-Process msiexec.exe -ArgumentList '/x', $e.Id, '/qn', '/norestart', 'IGNOREDEPENDENCIES=ALL' -Wait -PassThru
        Write-Host "Removed $($e.Name): exit $($p.ExitCode)"
    }
    # The removal can leave files behind. They can be renamed even when a program has them open.
    foreach ($f in @(Get-RuntimeFiles)) {
        & takeown.exe /f $f.FullName /a | Out-Null
        & icacls.exe $f.FullName /grant '*S-1-5-32-544:F' | Out-Null
        Rename-Item $f.FullName "$($f.Name).$([guid]::NewGuid().ToString('N')).removed"
        Write-Host "Renamed $($f.FullName), which was still there"
    }
    if ((Show-Runtime 'after removing it') -ne 0) { throw "the runtime is still there, so this test can't tell which one Revere uses" }
}

# --- Revere ------------------------------------------------------------------------------------------------------

# Starts Revere and waits for its page. Returns the process, and whether the page answered.
function Start-Revere([int]$Seconds) {
    # A second Revere would only say that one is running already.
    if (Get-Process revere -ErrorAction SilentlyContinue) { throw 'a Revere is already running' }
    $data = Join-Path $env:RUNNER_TEMP "revere-$([guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory -Force (Join-Path $data 'secret') | Out-Null
    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $app 'revere.exe'))
    $start.WorkingDirectory = $app
    $start.UseShellExecute = $false
    foreach ($a in '--headless', '--data-dir', $data, '--secret-dir', (Join-Path $data 'secret')) { $start.ArgumentList.Add($a) }
    # Only Windows' own folders: other tools on this machine bring runtime files of their own.
    $start.Environment['PATH'] = "$system;$env:windir"
    $process = [Diagnostics.Process]::Start($start)
    $answered = $false
    for ($i = 0; $i -lt $Seconds -and -not $answered -and -not $process.HasExited; $i++) {
        Start-Sleep -Seconds 1
        $answered = Test-Page
    }
    [pscustomobject]@{ Process = $process; Answered = $answered; Data = $data }
}

# Whether Windows could load Revere: making this folder is one of the first things it does. A page that doesn't answer
# isn't enough to tell, because Revere may only be slow. If a file is missing, Windows may also show a message and keep
# the process.
function Test-Loaded($Revere) {
    Test-Path (Join-Path $Revere.Data 'logs')
}

function Test-Page {
    try { $r = Invoke-WebRequest $page -TimeoutSec 5 } catch { return $false }
    $r.StatusCode -eq 200 -and $r.Content -match '<title>[^<]*Revere'
}

function Stop-Revere($Revere) {
    if ($Revere.Process.HasExited) { return }
    $Revere.Process.Kill()
    $Revere.Process.WaitForExit()
}

function Show-Failure($Revere, [datetime]$Since) {
    if (-not (Test-Loaded $Revere)) { Write-Host "Windows couldn't load Revere, or Revere ended at once" }
    elseif (-not $Revere.Process.HasExited) { Write-Host 'Revere is running, but its page gives no answer' }
    if ($Revere.Process.HasExited) { Write-Host ('Revere ended with exit code 0x{0:X8}' -f $Revere.Process.ExitCode) }
    Get-ChildItem $Revere.Data -Recurse -File -Include *.log, *.txt | ForEach-Object {
        Write-Host "--- $($_.FullName)"; Get-Content $_.FullName -Tail 40 | Out-Host
    }
    Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Level = 2; StartTime = $Since } -MaxEvents 5 -ErrorAction SilentlyContinue |
        ForEach-Object { Write-Host "--- Windows' log, $($_.ProviderName):"; Write-Host $_.Message }
}

# The release of the build tools that linked a program, from its file header.
function Get-LinkerVersion([string]$Path) {
    $b = [IO.File]::ReadAllBytes($Path)
    $header = [BitConverter]::ToInt32($b, 0x3C)
    [version]::new($b[$header + 26], $b[$header + 27])
}

# --- The test ----------------------------------------------------------------------------------------------------

Show-Runtime 'as this machine comes' | Out-Null
Remove-Runtime
if (Test-Page) { throw "something already answers on $page" }

$log = Join-Path $env:RUNNER_TEMP 'revere_setup.log'
$p = Start-Process $Installer -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$log`"" -Wait -PassThru
Get-Content $log -ErrorAction SilentlyContinue | Where-Object { $_ -match 'vc_redist|Process exit code|Need to restart' } | Out-Host
if ($p.ExitCode -ne 0 -or -not (Test-Path (Join-Path $app 'revere.exe'))) {
    Get-Content $log -Tail 60 -ErrorAction SilentlyContinue | Out-Host
    throw "$(Split-Path $Installer -Leaf) didn't install: exit $($p.ExitCode)"
}
if ((Show-Runtime "after Revere's installer") -eq 0) { throw "Revere's installer brought no runtime" }

$since = Get-Date
$revere = Start-Revere 90
if ($revere.Answered) {
    # Not only at the first moment.
    Start-Sleep -Seconds 20
    $revere.Answered = -not $revere.Process.HasExited -and (Test-Page)
}
if (-not $revere.Answered) {
    Show-Failure $revere $since
    Stop-Revere $revere
    throw "Revere didn't start with only its installer's runtime"
}

$revere.Process.Refresh()
$loaded = @($revere.Process.Modules | Where-Object ModuleName -Match $runtimeName)
Write-Host 'Revere answers on its page. The runtime files it has loaded:'
foreach ($m in $loaded) { Write-Host "  $($m.FileName)  $($m.FileVersionInfo.FileVersionRaw)" }
Stop-Revere $revere
if (-not (Test-Loaded $revere)) { throw "Revere started without making its logs folder: Test-Loaded needs another sign" }
if ($loaded.Count -eq 0) { throw "Revere has no runtime file loaded, so this test shows nothing" }
if ($loaded | Where-Object { (Split-Path $_.FileName) -ne $system }) { throw "Revere loaded a runtime that isn't in $system" }

$tools = Get-LinkerVersion (Join-Path $app 'revere.exe')
$runtime = ($loaded | ForEach-Object { $_.FileVersionInfo.FileVersionRaw } | Sort-Object)[0]
Write-Host "Revere was built with build tools $tools, and runs with runtime $runtime"
# Only a warning, so that older releases can be tested too. A new installer shouldn't get here.
if ([version]::new($runtime.Major, $runtime.Minor) -lt $tools) {
    Write-Host "::warning::The installer's runtime ($runtime) is older than the build tools ($tools)"
}

# Without any runtime Revere must not start.
Remove-Runtime
$without = Start-Revere 30
$started = $without.Answered -or (Test-Loaded $without)
# If it ended by itself, it has to be because of the missing file (C0000135). Still running is fine: that's the message.
$ended = if ($without.Process.HasExited) { '{0:X8}' -f $without.Process.ExitCode }
Stop-Revere $without
if ($started) { throw 'Revere also starts without a runtime, so this test shows nothing' }
if ($ended -and $ended -ne 'C0000135') { throw "Revere ended for another reason than a missing file: exit code 0x$ended" }
Write-Host "Without a runtime Windows does not load Revere, as expected ($(if ($ended) { "exit code 0x$ended" } else { 'it stayed at a message' }))."
Write-Host "Passed: Revere starts with only its installer's runtime ($runtime)."

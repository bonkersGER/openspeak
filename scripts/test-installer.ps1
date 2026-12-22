# Installs the installer from scripts\build-installer.ps1 silently into a temporary folder,
# checks the result, installs again over it like an update, uninstalls and checks that nothing is
# left. Only for this user, and as administrator also for all users with the firewall rule.
#
# Refuses to run where OpenSpeak is already installed the same way: the test would take over
# that installation and remove it.
param([string]$Setup)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
if (-not $Setup) {
    $Setup = Get-ChildItem (Join-Path $root 'client\build\installer\OpenSpeak-Setup-*.exe') |
        Sort-Object LastWriteTime | Select-Object -Last 1 -ExpandProperty FullName
}
if (-not $Setup -or -not (Test-Path $Setup)) { throw 'no installer, run scripts\build-installer.ps1 first' }
$version = [regex]::Match((Split-Path -Leaf $Setup), 'OpenSpeak-Setup-(.*)\.exe').Groups[1].Value
$appId = '{7B6E9658-7821-4A0A-BEC3-DF2B611B2FB3}_is1'
$uninstallKey = "Software\Microsoft\Windows\CurrentVersion\Uninstall\$appId"
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
$failed = $false

function Test-That([bool]$Condition, [string]$What) {
    if ($Condition) { Write-Host "ok      $What" } else { Write-Host "FAILED  $What"; $script:failed = $true }
}

function Install([string]$Mode, [string]$Folder, [string]$Log, [string[]]$Extra = @()) {
    # Not -Wait, which would also wait for the OpenSpeak it starts.
    $process = Start-Process $Setup -PassThru -ArgumentList (@('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART',
        "/$Mode", "/DIR=`"$Folder`"", "/LOG=`"$Log`"") + $Extra)
    $process.WaitForExit()
    return $process.ExitCode
}

# Not the output of netsh, which depends on the language of Windows.
function Test-Networks([string]$Program, [string]$When) {
    $networks = @(Get-NetFirewallRule -DisplayName OpenSpeak -ErrorAction SilentlyContinue | Where-Object {
        ($_ | Get-NetFirewallApplicationFilter).Program -eq $Program } | ForEach-Object { "$($_.Profile)" })
    Test-That (($networks -join '; ') -eq 'Domain, Private') "firewall rule only for private and company networks $When"
}

function Test-Mode([string]$Mode) {
    Write-Host "--- $Mode"
    $hive = if ($Mode -eq 'ALLUSERS') { 'HKLM:' } else { 'HKCU:' }
    $menu = if ($Mode -eq 'ALLUSERS') { [Environment]::GetFolderPath('CommonPrograms') } else { [Environment]::GetFolderPath('Programs') }
    $shortcut = Join-Path $menu 'OpenSpeak.lnk'
    if (Test-Path "$hive\$uninstallKey") {
        Write-Host "skipped: OpenSpeak is installed here already ($Mode)"
        return
    }
    $folder = Join-Path ([IO.Path]::GetTempPath()) ('openspeak-install-' + [Guid]::NewGuid())
    $log = "$folder.log"
    try {
        Test-That ((Install $Mode $folder $log @('/NOUPDATECHECK')) -eq 0) 'installs'
        $program = Join-Path $folder 'openspeak.exe'
        foreach ($file in 'openspeak.exe', 'Qt6Core.dll', 'platforms\qwindows.dll', 'iconengines\qsvgicon.dll',
                'vcruntime140.dll', 'msvcp140.dll', 'translations\qt_de.qm', 'LICENSE.txt', 'licenses\Qt.txt', 'licenses\FFmpeg.txt',
                'licenses\opus.txt', 'unins000.exe') {
            Test-That (Test-Path (Join-Path $folder $file)) "with $file"
        }
        foreach ($file in 'openspeak-cli.exe', 'openspeak-app-tests.exe', 'Qt6Test.dll', 'icuuc.dll') {
            Test-That (-not (Test-Path (Join-Path $folder $file))) "without $file"
        }
        $output = Join-Path ([IO.Path]::GetTempPath()) ('openspeak-version-' + [Guid]::NewGuid())
        $run = Start-Process $program '--version' -Wait -PassThru -NoNewWindow -RedirectStandardOutput $output -RedirectStandardError "$output.err"
        $printed = (Get-Content -Raw $output).Trim()
        Test-That ($run.ExitCode -eq 0 -and $printed -eq "OpenSpeak $version") "starts and says ""$printed"" $(Get-Content -Raw "$output.err")"
        Remove-Item $output, "$output.err"
        Test-That ((Get-ItemProperty "$hive\$uninstallKey").DisplayVersion -eq $version) 'is listed under Apps'
        Test-That (Test-Path $shortcut) 'has a start menu entry'
        $rule = (netsh advfirewall firewall show rule name=OpenSpeak verbose | Out-String) -like "*$program*"
        Test-That ($rule -eq ($Mode -eq 'ALLUSERS')) "firewall rule only for all users"
        if ($Mode -eq 'ALLUSERS') {
            Test-Networks $program 'after installing'
            # The rule of older versions, for all networks, which an update replaces.
            netsh advfirewall firewall delete rule name=OpenSpeak "program=$program" | Out-Null
            netsh advfirewall firewall add rule name=OpenSpeak dir=in action=allow protocol=udp "program=$program" enable=yes | Out-Null
        }

        $policy = "$hive\Software\OpenSpeak\Policy"
        Test-That ((Get-ItemProperty $policy -ErrorAction SilentlyContinue).NoUpdateCheck -eq 1) 'without update check when asked'
        $links = "$hive\Software\Classes\openspeak"
        $command = (Get-ItemProperty "$links\shell\open\command" -ErrorAction SilentlyContinue).'(default)'
        Test-That ($command -eq """$program"" ""%1""" -and (Get-ItemProperty $links).'URL Protocol' -eq '') 'opens openspeak:// links'

        # Like an update from the program itself, which starts it again afterwards.
        Test-That ((Install $Mode $folder $log @('/CLOSEAPPLICATIONS', '/RESTARTAPP')) -eq 0) 'installs again over it'
        $deadline = (Get-Date).AddSeconds(20)
        do {
            # Windows may spell the folder differently (ADMINI~1), but its name is unique.
            $running = Get-Process openspeak -ErrorAction SilentlyContinue |
                Where-Object { $_.Path -like "*\$(Split-Path -Leaf $folder)\openspeak.exe" }
            if (-not $running) { Start-Sleep -Milliseconds 500 }
        } while (-not $running -and (Get-Date) -lt $deadline)
        Test-That ([bool]$running) 'and starts OpenSpeak again'
        $running | Stop-Process -Force
        $running | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
        if ($Mode -eq 'ALLUSERS') {
            $rules = (netsh advfirewall firewall show rule name=OpenSpeak verbose | Select-String -SimpleMatch $program).Count
            Test-That ($rules -eq 1) 'still with one firewall rule'
            Test-Networks $program 'after an update'
        }

        $uninstall = Start-Process (Join-Path $folder 'unins000.exe') -Wait -PassThru -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
        Test-That ($uninstall.ExitCode -eq 0) 'uninstalls'
        # The uninstaller hands over to a copy of itself and ends before the work is done.
        $deadline = (Get-Date).AddSeconds(60)
        while ((Test-Path $folder) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 500 }
        Test-That (-not (Test-Path $folder)) 'leaves no files'
        Test-That (-not (Test-Path "$hive\$uninstallKey")) 'is no longer listed'
        Test-That (-not (Test-Path $shortcut)) 'leaves no start menu entry'
        Test-That (-not (Test-Path $policy)) 'leaves no policy'
        Test-That (-not (Test-Path $links)) 'leaves no link handler'
        $rule = (netsh advfirewall firewall show rule name=OpenSpeak verbose | Out-String) -like "*$program*"
        Test-That (-not $rule) 'leaves no firewall rule'
    } finally {
        # Whatever went wrong, the test installation must not stay behind.
        $uninstaller = Join-Path $folder 'unins000.exe'
        if (Test-Path $uninstaller) {
            Start-Process $uninstaller -Wait -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
            Start-Sleep -Seconds 5
        }
        if ($script:failed -and (Test-Path $log)) { Get-Content $log | Select-Object -Last 40 | Out-Host }
        Remove-Item $log -ErrorAction SilentlyContinue
    }
}

Test-Mode 'CURRENTUSER'
if ($admin) { Test-Mode 'ALLUSERS' } else { Write-Host '--- ALLUSERS skipped: needs administrator rights' }
# Explicitly, because the last program's exit code would otherwise count in GitHub Actions.
if ($failed) { exit 1 }
exit 0

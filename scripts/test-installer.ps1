# Installs the installer from scripts\build-installer.ps1 silently into a temporary folder,
# checks the result, installs again over it like an update, uninstalls and checks that nothing is
# left. Then the same over an old version, which it downloads: an update must leave exactly what a new
# installation brings. Only for this user, and as administrator also for all users with the firewall rule.
#
# Refuses to run where OpenSpeak is already installed the same way: the test would take over
# that installation and remove it.
#
# -NoStart leaves out that OpenSpeak starts again after an update. It would start with the settings
# and the profile of whoever runs the test, and disturb an OpenSpeak that they are using.
param([string]$Setup, [switch]$NoStart)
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

# The last version with Qt 6.10.3. Newer ones come with another Qt and other plugins.
$oldVersion = '0.1.28'
$oldHash = '16970F89479B6E6595C1F05BA0547633E891CF27A639022B3592F11D5689CF4C'
$oldSetup = Join-Path $root ".tools\old-versions\OpenSpeak-Setup-$oldVersion.exe"
if (-not (Test-Path $oldSetup)) {
    New-Item -ItemType Directory -Force (Split-Path $oldSetup) | Out-Null
    # Windows PowerShell gets much slower by showing the progress.
    $ProgressPreference = 'SilentlyContinue'
    Invoke-WebRequest -UseBasicParsing -OutFile $oldSetup `
        "https://github.com/bonkersGER/openspeak/releases/download/v$oldVersion/OpenSpeak-Setup-$oldVersion.exe"
}
if ((Get-FileHash -Algorithm SHA256 $oldSetup).Hash -ne $oldHash) { throw "$oldSetup is not OpenSpeak $oldVersion, delete it" }

# Without a mode, the installer decides itself: as before, or for all users.
function Install([string]$Mode, [string]$Folder, [string]$Log, [string[]]$Extra = @(), [string]$From = $Setup) {
    if ($Mode) { $Extra += "/$Mode" }
    # Not -Wait, which would also wait for the OpenSpeak it starts.
    $process = Start-Process $From -PassThru -ArgumentList (@('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART',
        "/DIR=`"$Folder`"", "/LOG=`"$Log`"") + $Extra)
    $process.WaitForExit()
    return $process.ExitCode
}

# Runs the program, which also checks that Qt finds its plugins.
function Test-Start([string]$Program, [string]$Expected) {
    $output = Join-Path ([IO.Path]::GetTempPath()) ('openspeak-version-' + [Guid]::NewGuid())
    $run = Start-Process $Program '--version' -Wait -PassThru -NoNewWindow -RedirectStandardOutput $output -RedirectStandardError "$output.err"
    $printed = "$(Get-Content -Raw $output)".Trim()
    Test-That ($run.ExitCode -eq 0 -and $printed -eq "OpenSpeak $Expected") "starts and says ""$printed"" $(Get-Content -Raw "$output.err")"
    Remove-Item $output, "$output.err"
}

# What is installed, without what the installer writes for uninstalling.
function Get-Installed([string]$Folder) {
    Get-ChildItem $Folder -Recurse -File | ForEach-Object { $_.FullName.Substring((Get-Item $Folder).FullName.Length + 1) } |
        Where-Object { $_ -notlike 'unins0*' } | Sort-Object
}

function Uninstall([string]$Folder) {
    $uninstall = Start-Process (Join-Path $Folder 'unins000.exe') -Wait -PassThru -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
    Test-That ($uninstall.ExitCode -eq 0) 'uninstalls'
    # The uninstaller hands over to a copy of itself and ends before the work is done.
    $deadline = (Get-Date).AddSeconds(60)
    while ((Test-Path $Folder) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 500 }
    Test-That (-not (Test-Path $Folder)) 'leaves no files'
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
    # OpenSpeak updates itself without naming the mode, which must stay the same then. Not where
    # OpenSpeak is installed the other way: the installer could take that one for the one to update.
    $other = if ($Mode -eq 'ALLUSERS') { 'HKCU:' } else { 'HKLM:' }
    $keep = if (Test-Path "$other\$uninstallKey") { $Mode } else { '' }
    if ($keep) { Write-Host 'names the mode for updates, too: OpenSpeak is installed here the other way' }
    # For all users is the default.
    $first = if ($Mode -eq 'ALLUSERS') { $keep } else { $Mode }
    $folder = Join-Path ([IO.Path]::GetTempPath()) ('openspeak-install-' + [Guid]::NewGuid())
    $log = "$folder.log"
    try {
        Test-That ((Install $first $folder $log @('/NOUPDATECHECK')) -eq 0) 'installs'
        $program = Join-Path $folder 'openspeak.exe'
        foreach ($file in 'openspeak.exe', 'Qt6Core.dll', 'platforms\qwindows.dll', 'iconengines\qsvgicon.dll',
                'vcruntime140.dll', 'msvcp140.dll', 'translations\qt_de.qm', 'LICENSE.txt', 'licenses\Qt.txt', 'licenses\FFmpeg.txt',
                'licenses\opus.txt', 'unins000.exe') {
            Test-That (Test-Path (Join-Path $folder $file)) "with $file"
        }
        foreach ($file in 'openspeak-cli.exe', 'openspeak-app-tests.exe', 'Qt6Test.dll', 'icuuc.dll') {
            Test-That (-not (Test-Path (Join-Path $folder $file))) "without $file"
        }
        Test-Start $program $version
        $fresh = Get-Installed $folder
        Test-That ((Get-ItemProperty "$hive\$uninstallKey").DisplayVersion -eq $version) 'is listed under Apps'
        Test-That (Test-Path $shortcut) 'has a start menu entry'
        $rule = (netsh advfirewall firewall show rule name=OpenSpeak verbose | Out-String) -like "*$program*"
        Test-That ($rule -eq ($Mode -eq 'ALLUSERS')) "firewall rule only for all users"

        $policy = "$hive\Software\OpenSpeak\Policy"
        Test-That ((Get-ItemProperty $policy -ErrorAction SilentlyContinue).NoUpdateCheck -eq 1) 'without update check when asked'
        $links = "$hive\Software\Classes\openspeak"
        $command = (Get-ItemProperty "$links\shell\open\command" -ErrorAction SilentlyContinue).'(default)'
        Test-That ($command -eq """$program"" ""%1""" -and (Get-ItemProperty $links).'URL Protocol' -eq '') 'opens openspeak:// links'

        # Like an update from the program itself, which starts it again afterwards.
        $extra = @('/CLOSEAPPLICATIONS')
        if (-not $NoStart) { $extra += '/RESTARTAPP' }
        Test-That ((Install $keep $folder $log $extra) -eq 0) 'installs again over it'
        Test-That ((Test-Path "$hive\$uninstallKey") -and ($keep -or -not (Test-Path "$other\$uninstallKey"))) 'in the same mode'
        if (-not $NoStart) {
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
        }
        if ($Mode -eq 'ALLUSERS') {
            $rules = (netsh advfirewall firewall show rule name=OpenSpeak verbose | Select-String -SimpleMatch $program).Count
            Test-That ($rules -eq 1) 'still with one firewall rule'
        }

        Uninstall $folder
        Test-That (-not (Test-Path "$hive\$uninstallKey")) 'is no longer listed'
        Test-That (-not (Test-Path $shortcut)) 'leaves no start menu entry'
        Test-That (-not (Test-Path $policy)) 'leaves no policy'
        Test-That (-not (Test-Path $links)) 'leaves no link handler'
        $rule = (netsh advfirewall firewall show rule name=OpenSpeak verbose | Out-String) -like "*$program*"
        Test-That (-not $rule) 'leaves no firewall rule'

        # Files that the new version no longer brings must go, or Qt may trip over them.
        Test-That ((Install $Mode $folder $log -From $oldSetup) -eq 0) "installs $oldVersion"
        Test-Start $program $oldVersion
        Test-That ((Install $keep $folder $log @('/CLOSEAPPLICATIONS')) -eq 0) "installs $version over $oldVersion"
        Test-That ((Test-Path "$hive\$uninstallKey") -and ($keep -or -not (Test-Path "$other\$uninstallKey"))) 'in the same mode'
        Test-Start $program $version
        $different = Compare-Object $fresh @(Get-Installed $folder) |
            ForEach-Object { $(if ($_.SideIndicator -eq '=>') { 'left over: ' } else { 'missing: ' }) + $_.InputObject }
        Test-That (-not $different) "with the same files as a new installation $($different -join ', ')"
        Uninstall $folder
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

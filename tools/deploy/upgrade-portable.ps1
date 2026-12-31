#Requires -Version 7
[CmdletBinding()]
param(
    # Target portable installation directory (e.g. 'E:\Program Files (x86)\dubhe_0.1.0_windows_x64\dubhe-0.1.0'
    # or a versionless directory such as 'E:\Apps\Dubhe') OR its parent directory
    # (e.g. 'E:\Program Files (x86)\dubhe_0.1.0_windows_x64').
    # When omitted, uses $env:DUBHE_PORTABLE_DIR or auto-detects a single running external portable Dubhe.
    [string]$TargetDirectory,

    # Source portable ZIP archive. Defaults to the latest dist/dubhe_*_windows_x64.zip.
    # Ignored when -Build or -Repackage is specified.
    [string]$ZipPath,

    # Incrementally build Release MSIX and update dist/ portable ZIP before upgrading.
    [switch]$Build,

    # Repackage existing Release MSIX into dist/ portable ZIP (-SkipBuild) before upgrading.
    [switch]$Repackage,

    # Bundle standalone dubhe-bridge.exe when -Build or -Repackage is used.
    [switch]$IncludeBridgeExe,

    # Save the resolved target directory to user environment variable DUBHE_PORTABLE_DIR.
    [switch]$SaveDefault,

    # Upgrade the target directory without relaunching Dubhe.
    [switch]$NoLaunch,

    # Force running the close/swap/relaunch phase in a detached console window.
    [switch]$Detached,

    # Seconds to wait for Dubhe to gracefully flush state.json and exit.
    [ValidateRange(5, 600)]
    [int]$ShutdownTimeoutSeconds = 60,

    # Internal handoff manifest path used by the detached upgrade console.
    [string]$ApplyStagedManifest
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'PortableSettings.ps1')
. (Join-Path $PSScriptRoot 'PortableDeployment.ps1')

$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$distRoot = Join-Path $repoRoot 'dist'
$portableScript = Join-Path $PSScriptRoot 'build-portable-release.ps1'

function Format-QuotedProcessArgument
{
    param([Parameter(Mandatory)][string]$Value)

    if ($Value -notmatch '[\s"]')
    {
        return $Value
    }

    return '"' + ($Value -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
}

function Get-ProcessesUnderDirectories
{
    param(
        [Parameter(Mandatory)][string[]]$Directories,
        [string[]]$Names = @()
    )

    $prefixes = @($Directories |
        Where-Object { -not [string]::IsNullOrWhiteSpace($_) } |
        ForEach-Object { [System.IO.Path]::GetFullPath($_).TrimEnd('\') + '\' } |
        Sort-Object -Unique)

    if ($prefixes.Count -eq 0)
    {
        return @()
    }

    $candidates = @(if ($Names.Count -gt 0)
    {
        Get-Process -Name $Names -ErrorAction SilentlyContinue
    }
    else
    {
        Get-Process -ErrorAction SilentlyContinue
    })

    $matched = [System.Collections.Generic.List[System.Diagnostics.Process]]::new()
    foreach ($process in $candidates)
    {
        $path = $null
        try
        {
            $path = $process.Path
        }
        catch
        {
            continue
        }
        if ([string]::IsNullOrWhiteSpace($path))
        {
            continue
        }

        $fullPath = [System.IO.Path]::GetFullPath($path)
        foreach ($prefix in $prefixes)
        {
            if ($fullPath.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase))
            {
                $matched.Add($process)
                break
            }
        }
    }

    return $matched.ToArray()
}

function Stop-PortableInstallationGracefully
{
    param(
        [Parameter(Mandatory)][string[]]$Directories,
        [int]$TimeoutSeconds = 60
    )

    $terminalProcesses = @(Get-ProcessesUnderDirectories -Directories $Directories -Names @('dubhe', 'winmux', 'WindowsTerminal'))
    if ($terminalProcesses.Count -gt 0)
    {
        Write-Host ("Requesting graceful close for {0} running Dubhe process(es) so state.json can be flushed..." -f $terminalProcesses.Count) -ForegroundColor Cyan
        foreach ($process in $terminalProcesses)
        {
            try
            {
                $null = $process.CloseMainWindow()
            }
            catch
            {
            }
        }

        $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
        $nextReminder = [DateTime]::UtcNow.AddSeconds(5)
        while ($true)
        {
            $alive = @(Get-ProcessesUnderDirectories -Directories $Directories -Names @('dubhe', 'winmux', 'WindowsTerminal'))
            if ($alive.Count -eq 0)
            {
                break
            }

            if ([DateTime]::UtcNow -ge $deadline)
            {
                $pids = ($alive | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', '
                throw "Dubhe is still running after ${TimeoutSeconds}s ($pids). Close it normally so its session can be saved, then retry."
            }

            if ([DateTime]::UtcNow -ge $nextReminder)
            {
                Write-Host 'Waiting for Dubhe to save session state and exit (if a close confirmation dialog is open, please confirm it)...' -ForegroundColor Yellow
                $nextReminder = [DateTime]::UtcNow.AddSeconds(5)
            }

            Start-Sleep -Milliseconds 250
        }
    }

    # Wait briefly for ConPTY/helper processes (OpenConsole.exe, dubhe-bridge.exe, etc.)
    # launched from the target directory to release file locks after dubhe.exe exits.
    $helperDeadline = [DateTime]::UtcNow.AddSeconds(15)
    while ($true)
    {
        $remaining = @(Get-ProcessesUnderDirectories -Directories $Directories)
        if ($remaining.Count -eq 0)
        {
            break
        }
        if ([DateTime]::UtcNow -ge $helperDeadline)
        {
            $summary = ($remaining | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', '
            throw "Files in the target installation are still in use by: $summary. Close them and retry."
        }
        Start-Sleep -Milliseconds 250
    }

    if ($terminalProcesses.Count -gt 0)
    {
        # Give final state.json writes a brief moment to settle on disk.
        Start-Sleep -Milliseconds 300
    }
}

function Resolve-SourceZip
{
    param([string]$RequestedZipPath)

    if (-not [string]::IsNullOrWhiteSpace($RequestedZipPath))
    {
        $resolved = if ([System.IO.Path]::IsPathRooted($RequestedZipPath))
        {
            [System.IO.Path]::GetFullPath($RequestedZipPath)
        }
        else
        {
            [System.IO.Path]::GetFullPath((Join-Path $repoRoot $RequestedZipPath))
        }
        if (-not (Test-Path -LiteralPath $resolved -PathType Leaf))
        {
            throw "Portable ZIP archive was not found: $resolved"
        }
        return $resolved
    }

    if (-not (Test-Path -LiteralPath $distRoot -PathType Container))
    {
        throw "No dist directory found at $distRoot. Run with -Build or pass -ZipPath."
    }

    $latestZip = Get-ChildItem -LiteralPath $distRoot -File -Filter 'dubhe_*_windows_x64.zip' |
        Sort-Object LastWriteTimeUtc -Descending |
        Select-Object -First 1
    if (-not $latestZip)
    {
        throw "No portable ZIP matching dist\dubhe_*_windows_x64.zip was found. Run with -Build, -Repackage, or pass -ZipPath."
    }

    return $latestZip.FullName
}

function Get-PortableZipRootName
{
    param([Parameter(Mandatory)][string]$ArchivePath)

    $entries = @(& tar.exe -tf $ArchivePath)
    if ($LASTEXITCODE -ne 0 -or $entries.Count -eq 0)
    {
        throw "Unable to inspect portable ZIP archive: $ArchivePath"
    }

    $topDirs = @($entries |
        ForEach-Object { ($_ -replace '\\', '/').Split('/')[0] } |
        Where-Object { -not [string]::IsNullOrWhiteSpace($_) } |
        Sort-Object -Unique)

    if ($topDirs.Count -ne 1)
    {
        throw "Portable ZIP must contain a single root directory, found: $($topDirs -join ', ')"
    }

    $rootName = $topDirs[0]
    $normalizedEntries = @($entries | ForEach-Object { $_ -replace '\\', '/' })
    foreach ($required in @("$rootName/.portable", "$rootName/dubhe.exe", "$rootName/dubhe-cli.exe", "$rootName/settings/settings.json"))
    {
        if ($normalizedEntries -notcontains $required)
        {
            throw "Portable ZIP validation failed; missing $required in $ArchivePath."
        }
    }

    return $rootName
}

function Invoke-ApplyStagedUpgrade
{
    param(
        [Parameter(Mandatory)][hashtable]$Manifest,
        [switch]$IsDetachedWindow
    )

    $stagedDirectory = [string]$Manifest['StagedDirectory']
    $deploymentPath = [string]$Manifest['DeploymentPath']
    $settingsSource = [string]$Manifest['SettingsSource']
    $parentDirectory = [string]$Manifest['ParentDirectory']
    $noLaunchFlag = [bool]$Manifest['NoLaunch']
    $timeoutSeconds = [int]$Manifest['ShutdownTimeoutSeconds']
    $sourceZip = [string]$Manifest['SourceZip']
    $sourceZipSha256 = [string]$Manifest['SourceZipSha256']
    $logPath = [string]$Manifest['LogPath']

    $transcriptStarted = $false
    if ($IsDetachedWindow -and -not [string]::IsNullOrWhiteSpace($logPath))
    {
        try
        {
            Start-Transcript -LiteralPath $logPath -Force | Out-Null
            $transcriptStarted = $true
        }
        catch
        {
        }
    }

    try
    {
        if ($IsDetachedWindow)
        {
            Write-Host '=== Dubhe Detached Portable Upgrade ===' -ForegroundColor Cyan
            Write-Host "Target : $deploymentPath"
            Write-Host "Source : $sourceZip"
            Start-Sleep -Milliseconds 1200
        }

        $directoriesToStop = [System.Collections.Generic.List[string]]::new()
        $directoriesToStop.Add($deploymentPath)
        if (-not [string]::IsNullOrWhiteSpace($settingsSource) -and
            -not $settingsSource.Equals($deploymentPath, [System.StringComparison]::OrdinalIgnoreCase))
        {
            $directoriesToStop.Add($settingsSource)
        }

        Stop-PortableInstallationGracefully -Directories $directoriesToStop.ToArray() -TimeoutSeconds $timeoutSeconds

        $effectiveSettingsDirectory = $null
        $deploymentSettings = Join-Path $deploymentPath 'settings'
        if ((Test-Path -LiteralPath (Join-Path $deploymentSettings 'settings.json') -PathType Leaf) -or
            (Test-Path -LiteralPath (Join-Path $deploymentSettings 'state.json') -PathType Leaf))
        {
            $effectiveSettingsDirectory = $deploymentSettings
        }
        elseif (-not [string]::IsNullOrWhiteSpace($settingsSource))
        {
            $candidateSettings = Join-Path $settingsSource 'settings'
            if (Test-Path -LiteralPath $candidateSettings -PathType Container)
            {
                $effectiveSettingsDirectory = $candidateSettings
            }
        }

        if ($effectiveSettingsDirectory)
        {
            Write-Host "Preserving settings and session state from $effectiveSettingsDirectory..." -ForegroundColor Cyan
            $stagedSettingsDirectory = Join-Path $stagedDirectory 'settings'
            $null = Merge-PortableSettingsDirectory `
                -SourceSettingsDirectory $effectiveSettingsDirectory `
                -DestinationSettingsDirectory $stagedSettingsDirectory `
                -NormalizeSettingsFile { param($path) Update-PortableSettingsFile -SettingsPath $path }
        }

        Write-Host "Atomically replacing $deploymentPath..." -ForegroundColor Cyan
        $swapResult = Invoke-AtomicDirectorySwap -StagedDirectory $stagedDirectory -TargetDirectory $deploymentPath
        $stagedDirectory = $null

        if (-not $swapResult.BackupRemoved -and $swapResult.BackupDirectory)
        {
            Write-Warning "Upgrade succeeded, but temporary backup could not be removed immediately: $($swapResult.BackupDirectory)"
        }

        $deployedSettingsPath = Join-Path $deploymentPath 'settings\settings.json'
        if (Test-Path -LiteralPath $deployedSettingsPath -PathType Leaf)
        {
            $deployedSettings = Get-Content -LiteralPath $deployedSettingsPath -Raw
            if ($deployedSettings -notmatch '"tabLayout"\s*:\s*"workspaceSidebar"')
            {
                throw 'The upgraded portable settings do not enable Workspace Sidebar.'
            }
        }

        $deploymentExecutable = Join-Path $deploymentPath 'dubhe.exe'
        if (-not $noLaunchFlag)
        {
            Write-Host "Launching upgraded Dubhe from $deploymentExecutable..." -ForegroundColor Cyan
            Invoke-WithoutTerminalRuntimeEnv {
                Start-Process -FilePath $deploymentExecutable -WorkingDirectory $deploymentPath
            }

            $started = $false
            for ($attempt = 0; $attempt -lt 40; $attempt++)
            {
                Start-Sleep -Milliseconds 250
                $started = [bool](Get-Process dubhe -ErrorAction SilentlyContinue |
                    Where-Object {
                        $_.Path -and
                        [System.IO.Path]::GetFullPath($_.Path).Equals($deploymentExecutable, [System.StringComparison]::OrdinalIgnoreCase)
                    } |
                    Select-Object -First 1)
                if ($started)
                {
                    break
                }
            }

            if (-not $started)
            {
                throw "Upgraded Dubhe did not start from $deploymentExecutable."
            }
        }

        Write-Host 'Dubhe portable upgrade completed.' -ForegroundColor Green
        return [pscustomobject]@{
            SourceZip = $sourceZip
            SourceZipSHA256 = $sourceZipSha256
            Deployment = $deploymentPath
            Launcher = $deploymentExecutable
            CommandLine = Join-Path $deploymentPath 'dubhe-cli.exe'
            SettingsPreservedFrom = $effectiveSettingsDirectory
            Detached = [bool]$IsDetachedWindow
            LogPath = if ($IsDetachedWindow) { $logPath } else { $null }
        }
    }
    finally
    {
        if ($stagedDirectory -and (Test-Path -LiteralPath $stagedDirectory))
        {
            try
            {
                $safeStaged = Assert-PortableChildPath -Path $stagedDirectory -Parent $parentDirectory
                Remove-Item -LiteralPath $safeStaged -Recurse -Force -ErrorAction SilentlyContinue
            }
            catch
            {
            }
        }

        if ($transcriptStarted)
        {
            try { Stop-Transcript | Out-Null } catch {}
        }
    }
}

# Phase 2 entry point when invoked in the detached swapper console.
if (-not [string]::IsNullOrWhiteSpace($ApplyStagedManifest))
{
    $resolvedManifestPath = [System.IO.Path]::GetFullPath($ApplyStagedManifest)
    if (-not (Test-Path -LiteralPath $resolvedManifestPath -PathType Leaf))
    {
        throw "Upgrade manifest not found: $resolvedManifestPath"
    }

    $manifest = Get-Content -LiteralPath $resolvedManifestPath -Raw | ConvertFrom-Json -AsHashtable -ErrorAction Stop
    try
    {
        $null = Invoke-ApplyStagedUpgrade -Manifest $manifest -IsDetachedWindow
        Remove-Item -LiteralPath $resolvedManifestPath -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 1500
        return
    }
    catch
    {
        Write-Host ''
        Write-Host "Upgrade failed: $($_.Exception.Message)" -ForegroundColor Red
        if ($manifest['LogPath'])
        {
            Write-Host "Log file: $($manifest['LogPath'])" -ForegroundColor Yellow
        }
        Write-Host 'Existing installation was preserved or rolled back. Press Enter to close this window.' -ForegroundColor Yellow
        try { $null = Read-Host } catch {}
        exit 1
    }
}

# Phase 1: build/select ZIP, resolve target, pre-stage alongside target, and either apply inline or detach.
if ($Build -and $Repackage)
{
    throw 'Pass either -Build or -Repackage, not both.'
}

if ($Build -or $Repackage)
{
    $buildArgs = @{
        NoLaunch = $true
    }
    if ($Repackage)
    {
        $buildArgs['SkipBuild'] = $true
    }
    if ($IncludeBridgeExe)
    {
        $buildArgs['IncludeBridgeExe'] = $true
    }

    $modeLabel = if ($Build) { 'Building and packaging' } else { 'Repackaging' }
    Write-Host "$modeLabel Dubhe portable Release in dist\..." -ForegroundColor Cyan
    $portableResult = $null
    & $portableScript @buildArgs | ForEach-Object {
        if ($_ -is [psobject] -and $_.PSObject.Properties['Package'])
        {
            $portableResult = $_
        }
        else
        {
            Write-Host $_
        }
    }
    if (-not $portableResult -or -not $portableResult.Package)
    {
        throw 'Portable build did not return a package path.'
    }
    $resolvedZip = [System.IO.Path]::GetFullPath($portableResult.Package)
}
else
{
    $resolvedZip = Resolve-SourceZip -RequestedZipPath $ZipPath
}

$zipRootName = Get-PortableZipRootName -ArchivePath $resolvedZip
$zipSha256 = (Get-FileHash -LiteralPath $resolvedZip -Algorithm SHA256).Hash
$runningPortables = @(Get-RunningPortableInstallDirectories)
$resolvedTarget = Resolve-PortableTargetDirectory `
    -TargetDirectory $TargetDirectory `
    -PackageDirectoryName $zipRootName `
    -RunningPortableDirectories $runningPortables `
    -RepositoryDistRoot $distRoot

if ($SaveDefault)
{
    [Environment]::SetEnvironmentVariable('DUBHE_PORTABLE_DIR', $resolvedTarget.DeploymentPath, 'User')
    $env:DUBHE_PORTABLE_DIR = $resolvedTarget.DeploymentPath
    Write-Host "Saved default target to user environment variable DUBHE_PORTABLE_DIR=$($resolvedTarget.DeploymentPath)" -ForegroundColor Green
}

New-Item -ItemType Directory -Path $resolvedTarget.ParentDirectory -Force | Out-Null

$systemTempRoot = [System.IO.Path]::GetFullPath([System.IO.Path]::GetTempPath())
$extractWorkRoot = Assert-PortableChildPath `
    -Path (Join-Path $systemTempRoot ('dubhe-upgrade-extract-{0}' -f [guid]::NewGuid().ToString('N'))) `
    -Parent $systemTempRoot
$leafName = Split-Path -Path $resolvedTarget.DeploymentPath -Leaf
$stagedDirectory = Assert-PortableChildPath `
    -Path (Join-Path $resolvedTarget.ParentDirectory ('.{0}.staged-{1}' -f $leafName, [guid]::NewGuid().ToString('N'))) `
    -Parent $resolvedTarget.ParentDirectory

$handoffLaunched = $false
try
{
    New-Item -ItemType Directory -Path $extractWorkRoot -Force | Out-Null
    Write-Host "Staging $resolvedZip next to $($resolvedTarget.DeploymentPath)..." -ForegroundColor Cyan
    & tar.exe -xf $resolvedZip -C $extractWorkRoot
    if ($LASTEXITCODE -ne 0)
    {
        throw "Extracting portable ZIP failed with exit code $($LASTEXITCODE): $resolvedZip"
    }

    $extractedRoot = Assert-PortableChildPath -Path (Join-Path $extractWorkRoot $zipRootName) -Parent $extractWorkRoot
    if (-not (Test-Path -LiteralPath (Join-Path $extractedRoot 'dubhe.exe') -PathType Leaf))
    {
        throw "Extracted archive does not contain dubhe.exe: $extractedRoot"
    }

    Copy-Item -LiteralPath $extractedRoot -Destination $stagedDirectory -Recurse
    Remove-Item -LiteralPath $extractWorkRoot -Recurse -Force
    $extractWorkRoot = $null

    $dirsToCheck = [System.Collections.Generic.List[string]]::new()
    $dirsToCheck.Add($resolvedTarget.DeploymentPath)
    if ($resolvedTarget.SettingsSource)
    {
        $dirsToCheck.Add($resolvedTarget.SettingsSource)
    }

    $isSelfUpgrade = Test-CurrentProcessInsideDirectory -Directories $dirsToCheck.ToArray()
    $useDetached = [bool]$Detached -or $isSelfUpgrade

    $logPath = Join-Path $systemTempRoot ('dubhe-portable-upgrade-{0}.log' -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
    $manifest = [ordered]@{
        StagedDirectory = $stagedDirectory
        DeploymentPath = $resolvedTarget.DeploymentPath
        SettingsSource = if ($resolvedTarget.SettingsSource) { $resolvedTarget.SettingsSource } else { '' }
        ParentDirectory = $resolvedTarget.ParentDirectory
        NoLaunch = [bool]$NoLaunch
        ShutdownTimeoutSeconds = $ShutdownTimeoutSeconds
        SourceZip = $resolvedZip
        SourceZipSha256 = $zipSha256
        LogPath = $logPath
    }

    if ($useDetached)
    {
        $manifestPath = Assert-PortableChildPath `
            -Path (Join-Path $systemTempRoot ('dubhe-upgrade-manifest-{0}.json' -f [guid]::NewGuid().ToString('N'))) `
            -Parent $systemTempRoot
        [System.IO.File]::WriteAllText(
            $manifestPath,
            ($manifest | ConvertTo-Json -Depth 4),
            [System.Text.UTF8Encoding]::new($false))

        $pwshExecutable = (Get-Command pwsh.exe -ErrorAction Stop).Source
        $argList = @(
            '-NoLogo',
            '-NoProfile',
            '-ExecutionPolicy', 'Bypass',
            '-File', (Format-QuotedProcessArgument -Value $PSCommandPath),
            '-ApplyStagedManifest', (Format-QuotedProcessArgument -Value $manifestPath)
        )

        $reason = if ($isSelfUpgrade) { 'current shell is running inside the target Dubhe installation' } else { '-Detached was requested' }
        Write-Host "Starting detached upgrade window ($reason)..." -ForegroundColor Cyan
        Write-Host "Target : $($resolvedTarget.DeploymentPath)" -ForegroundColor DarkCyan
        Write-Host "Log    : $logPath" -ForegroundColor DarkCyan
        Write-Host 'Dubhe will close gracefully to flush state.json, preserve settings\, swap files, and relaunch automatically.' -ForegroundColor Cyan

        Invoke-WithoutTerminalRuntimeEnv {
            Start-Process -FilePath $pwshExecutable `
                -ArgumentList $argList `
                -WorkingDirectory $resolvedTarget.ParentDirectory
        }

        $handoffLaunched = $true
        return [pscustomobject]@{
            SourceZip = $resolvedZip
            SourceZipSHA256 = $zipSha256
            Deployment = $resolvedTarget.DeploymentPath
            DetectionSource = $resolvedTarget.DetectionSource
            Detached = $true
            LogPath = $logPath
        }
    }

    $handoffLaunched = $true
    return Invoke-ApplyStagedUpgrade -Manifest $manifest
}
finally
{
    if ($extractWorkRoot -and (Test-Path -LiteralPath $extractWorkRoot))
    {
        Remove-Item -LiteralPath $extractWorkRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
    if (-not $handoffLaunched -and $stagedDirectory -and (Test-Path -LiteralPath $stagedDirectory))
    {
        Remove-Item -LiteralPath $stagedDirectory -Recurse -Force -ErrorAction SilentlyContinue
    }
}

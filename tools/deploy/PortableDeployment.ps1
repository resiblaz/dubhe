function Get-PortableSettingsSource
{
    param(
        [Parameter(Mandatory)][string]$OutputDirectory,
        [Parameter(Mandatory)][string]$DeploymentDirectory
    )

    if (Test-Path -LiteralPath (Join-Path $DeploymentDirectory 'settings\settings.json') -PathType Leaf)
    {
        return [System.IO.Path]::GetFullPath($DeploymentDirectory)
    }

    # Prefer an existing Dubhe installation, then migrate legacy Winmux or
    # portable Terminal layouts. Only direct, versioned children of this output root count.
    $candidates = foreach ($directory in Get-ChildItem -LiteralPath $OutputDirectory -Directory -ErrorAction SilentlyContinue)
    {
        if (($directory.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0)
        {
            continue
        }
        if ($directory.Name -match '^(dubhe|winmux|terminal)-(\d+\.\d+\.\d+(?:\.\d+)?)$' -and
            (Test-Path -LiteralPath (Join-Path $directory.FullName 'settings\settings.json') -PathType Leaf))
        {
            $brandPriority = switch ($Matches[1])
            {
                'dubhe' { 2 }
                'winmux' { 1 }
                default { 0 }
            }
            $normalizedVersion = if ($Matches[2].Split('.').Count -eq 3) { "$($Matches[2]).0" } else { $Matches[2] }
            [pscustomobject]@{
                Path = $directory.FullName
                BrandPriority = $brandPriority
                Version = [version]$normalizedVersion
            }
        }
    }
    $source = $candidates | Sort-Object -Property @(
        @{ Expression = 'BrandPriority'; Descending = $true },
        @{ Expression = 'Version'; Descending = $true }
    ) | Select-Object -First 1
    if ($source)
    {
        return $source.Path
    }
}

function Assert-PortableChildPath
{
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][string]$Parent
    )

    $fullPath = [System.IO.Path]::GetFullPath($Path)
    $fullParent = [System.IO.Path]::GetFullPath($Parent).TrimEnd('\') + '\'
    if (-not $fullPath.StartsWith($fullParent, [System.StringComparison]::OrdinalIgnoreCase))
    {
        throw "Path is outside the expected parent directory: $fullPath"
    }

    return $fullPath
}

function Test-PortableInstallDirectory
{
    param([Parameter(Mandatory)][string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Container))
    {
        return $false
    }

    foreach ($marker in @('dubhe.exe', 'winmux.exe', 'WindowsTerminal.exe', '.portable', 'settings\settings.json', 'settings\state.json'))
    {
        if (Test-Path -LiteralPath (Join-Path $Path $marker) -PathType Leaf)
        {
            return $true
        }
    }

    return $false
}

function Get-RunningPortableInstallDirectories
{
    $directories = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($process in @(Get-Process dubhe, winmux, WindowsTerminal -ErrorAction SilentlyContinue))
    {
        if (-not $process.Path)
        {
            continue
        }

        $directory = [System.IO.Path]::GetFullPath((Split-Path -Path $process.Path -Parent))
        if (Test-Path -LiteralPath (Join-Path $directory '.portable') -PathType Leaf)
        {
            $null = $directories.Add($directory)
        }
    }

    return @($directories | Sort-Object)
}

function Resolve-PortableTargetDirectory
{
    param(
        [string]$TargetDirectory,
        [Parameter(Mandatory)][string]$PackageDirectoryName,
        [string]$EnvironmentTarget = $env:DUBHE_PORTABLE_DIR,
        [string[]]$RunningPortableDirectories = @(),
        [string]$RepositoryDistRoot = ''
    )

    $candidate = $null
    $detectionSource = $null

    if (-not [string]::IsNullOrWhiteSpace($TargetDirectory))
    {
        $candidate = [System.IO.Path]::GetFullPath($TargetDirectory.Trim())
        $detectionSource = 'parameter'
    }
    elseif (-not [string]::IsNullOrWhiteSpace($EnvironmentTarget))
    {
        $candidate = [System.IO.Path]::GetFullPath($EnvironmentTarget.Trim())
        $detectionSource = 'environment'
    }
    else
    {
        $uniqueRunning = @($RunningPortableDirectories |
            Where-Object { -not [string]::IsNullOrWhiteSpace($_) } |
            ForEach-Object { [System.IO.Path]::GetFullPath($_).TrimEnd('\') } |
            Sort-Object -Unique)

        $normalizedDistPrefix = if ([string]::IsNullOrWhiteSpace($RepositoryDistRoot))
        {
            $null
        }
        else
        {
            [System.IO.Path]::GetFullPath($RepositoryDistRoot).TrimEnd('\') + '\'
        }

        $externalRunning = @(if ($normalizedDistPrefix)
        {
            $uniqueRunning | Where-Object {
                -not ($_.Equals($normalizedDistPrefix.TrimEnd('\'), [System.StringComparison]::OrdinalIgnoreCase) -or
                      ($_.TrimEnd('\') + '\').StartsWith($normalizedDistPrefix, [System.StringComparison]::OrdinalIgnoreCase))
            }
        }
        else
        {
            $uniqueRunning
        })

        if ($externalRunning.Count -eq 1)
        {
            $candidate = $externalRunning[0]
            $detectionSource = 'running-external'
        }
        elseif ($externalRunning.Count -gt 1)
        {
            throw "Multiple external portable Dubhe installations are running ($($externalRunning -join ', ')). Pass -TargetDirectory or set DUBHE_PORTABLE_DIR."
        }
        elseif ($uniqueRunning.Count -eq 1)
        {
            $candidate = $uniqueRunning[0]
            $detectionSource = 'running-local'
        }
        else
        {
            throw 'Unable to determine the target portable Dubhe directory. Pass -TargetDirectory or set the DUBHE_PORTABLE_DIR environment variable.'
        }
    }

    $candidate = $candidate.TrimEnd('\')
    $leafName = Split-Path -Path $candidate -Leaf
    $parent = Split-Path -Path $candidate -Parent
    if ([string]::IsNullOrWhiteSpace($parent))
    {
        throw "Refusing to use a drive root as the portable target directory: $candidate"
    }

    $isDirectInstall = (Test-PortableInstallDirectory -Path $candidate) -or
        ($leafName -match '^(dubhe|winmux|terminal)-(\d+\.\d+\.\d+(?:\.\d+)?)$')

    if ($isDirectInstall)
    {
        $deploymentPath = $candidate
        $parentDirectory = [System.IO.Path]::GetFullPath($parent)
        $settingsSource = Get-PortableSettingsSource -OutputDirectory $parentDirectory -DeploymentDirectory $deploymentPath
    }
    else
    {
        $parentDirectory = $candidate
        $deploymentPath = [System.IO.Path]::GetFullPath((Join-Path $parentDirectory $PackageDirectoryName))
        $settingsSource = if (Test-Path -LiteralPath $parentDirectory -PathType Container)
        {
            Get-PortableSettingsSource -OutputDirectory $parentDirectory -DeploymentDirectory $deploymentPath
        }
        else
        {
            $null
        }
    }

    return [pscustomobject]@{
        DeploymentPath = $deploymentPath
        ParentDirectory = $parentDirectory
        SettingsSource = $settingsSource
        DetectionSource = $detectionSource
    }
}

function Merge-PortableSettingsDirectory
{
    param(
        [Parameter(Mandatory)][string]$SourceSettingsDirectory,
        [Parameter(Mandatory)][string]$DestinationSettingsDirectory,
        [scriptblock]$NormalizeSettingsFile
    )

    if (-not (Test-Path -LiteralPath $SourceSettingsDirectory -PathType Container))
    {
        return $false
    }

    New-Item -ItemType Directory -Path $DestinationSettingsDirectory -Force | Out-Null
    Get-ChildItem -LiteralPath $SourceSettingsDirectory -Force |
        Copy-Item -Destination $DestinationSettingsDirectory -Recurse -Force

    $settingsPath = Join-Path $DestinationSettingsDirectory 'settings.json'
    if ($NormalizeSettingsFile -and (Test-Path -LiteralPath $settingsPath -PathType Leaf))
    {
        & $NormalizeSettingsFile $settingsPath
    }

    return $true
}

function Invoke-AtomicDirectorySwap
{
    param(
        [Parameter(Mandatory)][string]$StagedDirectory,
        [Parameter(Mandatory)][string]$TargetDirectory,
        [int]$MaxAttempts = 15,
        [int]$RetryDelayMilliseconds = 300
    )

    $resolvedTarget = [System.IO.Path]::GetFullPath($TargetDirectory).TrimEnd('\')
    $parentDirectory = [System.IO.Path]::GetFullPath((Split-Path -Path $resolvedTarget -Parent))
    $resolvedStaged = Assert-PortableChildPath -Path $StagedDirectory -Parent $parentDirectory
    $resolvedTarget = Assert-PortableChildPath -Path $resolvedTarget -Parent $parentDirectory
    $leafName = Split-Path -Path $resolvedTarget -Leaf

    if (-not (Test-Path -LiteralPath $resolvedStaged -PathType Container))
    {
        throw "Staged deployment directory does not exist: $resolvedStaged"
    }

    $backupDirectory = $null
    if (Test-Path -LiteralPath $resolvedTarget)
    {
        $backupDirectory = Assert-PortableChildPath `
            -Path (Join-Path $parentDirectory ('.{0}.backup-{1}' -f $leafName, [guid]::NewGuid().ToString('N'))) `
            -Parent $parentDirectory

        $movedBackup = $false
        $lastError = $null
        for ($attempt = 1; $attempt -le $MaxAttempts; $attempt++)
        {
            try
            {
                Move-Item -LiteralPath $resolvedTarget -Destination $backupDirectory -ErrorAction Stop
                $movedBackup = $true
                break
            }
            catch
            {
                $lastError = $_
                if ($attempt -lt $MaxAttempts)
                {
                    Start-Sleep -Milliseconds $RetryDelayMilliseconds
                }
            }
        }
        if (-not $movedBackup)
        {
            throw "Failed to move existing deployment aside ($resolvedTarget -> $backupDirectory). Another process may still hold files open. Last error: $($lastError.Exception.Message)"
        }
    }

    try
    {
        $movedNew = $false
        $lastError = $null
        for ($attempt = 1; $attempt -le $MaxAttempts; $attempt++)
        {
            try
            {
                Move-Item -LiteralPath $resolvedStaged -Destination $resolvedTarget -ErrorAction Stop
                $movedNew = $true
                break
            }
            catch
            {
                $lastError = $_
                if ($attempt -lt $MaxAttempts)
                {
                    Start-Sleep -Milliseconds $RetryDelayMilliseconds
                }
            }
        }
        if (-not $movedNew)
        {
            throw "Failed to activate staged deployment ($resolvedStaged -> $resolvedTarget). Last error: $($lastError.Exception.Message)"
        }
    }
    catch
    {
        if ($backupDirectory -and (Test-Path -LiteralPath $backupDirectory) -and -not (Test-Path -LiteralPath $resolvedTarget))
        {
            Move-Item -LiteralPath $backupDirectory -Destination $resolvedTarget -ErrorAction SilentlyContinue
        }
        throw
    }

    $backupRemoved = $true
    if ($backupDirectory -and (Test-Path -LiteralPath $backupDirectory))
    {
        $backupRemoved = $false
        for ($attempt = 1; $attempt -le 5; $attempt++)
        {
            try
            {
                Remove-Item -LiteralPath $backupDirectory -Recurse -Force -ErrorAction Stop
                $backupRemoved = $true
                break
            }
            catch
            {
                if ($attempt -lt 5)
                {
                    Start-Sleep -Milliseconds $RetryDelayMilliseconds
                }
            }
        }
    }

    return [pscustomobject]@{
        TargetDirectory = $resolvedTarget
        BackupDirectory = if ($backupRemoved) { $null } else { $backupDirectory }
        BackupRemoved = $backupRemoved
    }
}

function Test-CurrentProcessInsideDirectory
{
    param(
        [Parameter(Mandatory)][string[]]$Directories,
        [int]$ProcessId = $PID
    )

    $prefixes = @($Directories |
        Where-Object { -not [string]::IsNullOrWhiteSpace($_) } |
        ForEach-Object { [System.IO.Path]::GetFullPath($_).TrimEnd('\') + '\' } |
        Sort-Object -Unique)

    if ($prefixes.Count -eq 0)
    {
        return $false
    }

    $processMap = @{}
    foreach ($proc in @(Get-CimInstance -ClassName Win32_Process -Property ProcessId, ParentProcessId, ExecutablePath -ErrorAction SilentlyContinue))
    {
        $processMap[[int]$proc.ProcessId] = $proc
    }

    $visited = [System.Collections.Generic.HashSet[int]]::new()
    $current = $ProcessId
    while ($current -gt 0 -and $visited.Add($current))
    {
        if (-not $processMap.ContainsKey($current))
        {
            break
        }

        $entry = $processMap[$current]
        if (-not [string]::IsNullOrWhiteSpace($entry.ExecutablePath))
        {
            $fullExe = [System.IO.Path]::GetFullPath($entry.ExecutablePath)
            foreach ($prefix in $prefixes)
            {
                if ($fullExe.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase))
                {
                    return $true
                }
            }
        }

        $current = [int]$entry.ParentProcessId
    }

    return $false
}

function Invoke-WithoutTerminalRuntimeEnv
{
    param([Parameter(Mandatory)][scriptblock]$ScriptBlock)

    $envNames = @(
        'WT_SESSION',
        'WT_PROFILE_ID',
        'WT_SETTINGS_DIR',
        'WT_WORKSPACE_ID',
        'WT_WORKSPACE_PIPE',
        'WT_WORKSPACE_WINDOW_ID'
    )

    $saved = @{}
    foreach ($name in $envNames)
    {
        $item = Get-Item -Path "Env:$name" -ErrorAction SilentlyContinue
        if ($null -ne $item)
        {
            $saved[$name] = $item.Value
            Remove-Item -Path "Env:$name" -ErrorAction SilentlyContinue
        }
    }

    try
    {
        & $ScriptBlock
    }
    finally
    {
        foreach ($name in $envNames)
        {
            if ($saved.ContainsKey($name))
            {
                Set-Item -Path "Env:$name" -Value $saved[$name]
            }
            else
            {
                Remove-Item -Path "Env:$name" -ErrorAction SilentlyContinue
            }
        }
    }
}

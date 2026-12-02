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
    $candidates = foreach ($directory in Get-ChildItem -LiteralPath $OutputDirectory -Directory)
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

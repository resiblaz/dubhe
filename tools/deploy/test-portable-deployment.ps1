Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'PortableSettings.ps1')
. (Join-Path $PSScriptRoot 'PortableDeployment.ps1')

$tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
$testRoot = [IO.Path]::GetFullPath((Join-Path $tempRoot ('winmux-deployment-tests-' + [guid]::NewGuid().ToString('N'))))
if (-not $testRoot.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid test directory.' }
$null = New-Item -ItemType Directory -Path $testRoot
$target = Join-Path $testRoot 'dubhe-2.0.0.0'
$assertions = 0

function Assert-Condition
{
    param([bool]$Condition, [string]$Message)

    if (-not $Condition)
    {
        throw $Message
    }
    $script:assertions++
}

function Add-SettingsFixture([string]$Name)
{
    $directory = Join-Path $testRoot $Name
    $settings = Join-Path $directory 'settings'
    $null = New-Item -ItemType Directory -Path $settings -Force
    [IO.File]::WriteAllText((Join-Path $settings 'settings.json'), '{}')
    return $directory
}

try
{
    # 1. Legacy & versioned settings-source discovery assertions
    Assert-Condition (-not (Get-PortableSettingsSource $testRoot $target)) 'An empty deployment should not have a settings source.'
    $firstLegacy = Add-SettingsFixture 'terminal-0.0.1.0'
    Assert-Condition ((Get-PortableSettingsSource $testRoot $target) -eq $firstLegacy) 'Legacy portable settings were not selected.'
    $latestLegacy = Add-SettingsFixture 'terminal-1.0.0.0'
    Assert-Condition ((Get-PortableSettingsSource $testRoot $target) -eq $latestLegacy) 'The newest legacy settings were not selected.'
    $null = Add-SettingsFixture '.dubhe-2.0.0.0.backup-test'
    $null = Add-SettingsFixture 'unrelated'
    $null = Add-SettingsFixture 'validation\dubhe-9.0.0.0'
    Assert-Condition ((Get-PortableSettingsSource $testRoot $target) -eq $latestLegacy) 'Backup, test, or nested settings were selected.'
    $priorWinmux = Add-SettingsFixture 'winmux-0.1.0.0'
    Assert-Condition ((Get-PortableSettingsSource $testRoot $target) -eq $priorWinmux) 'Existing Winmux preferences must take precedence over legacy Terminal settings.'
    $priorDubhe = Add-SettingsFixture 'dubhe-1.0.0'
    Assert-Condition ((Get-PortableSettingsSource $testRoot $target) -eq $priorDubhe) 'Existing Dubhe preferences must take precedence over legacy Winmux settings.'
    $newerDubhe = Add-SettingsFixture 'dubhe-1.1.0'
    Assert-Condition ((Get-PortableSettingsSource $testRoot $target) -eq $newerDubhe) 'Newer three-part Dubhe preferences should take precedence.'
    $null = Add-SettingsFixture 'dubhe-2.0.0.0'
    $null = Add-SettingsFixture 'dubhe-3.0.0'
    Assert-Condition ((Get-PortableSettingsSource $testRoot $target) -eq $target) 'Updating an installation must preserve its own settings.'

    # 2. Resolve-PortableTargetDirectory assertions (direct, versionless, parent, env, auto-detect)
    $resolveRoot = Join-Path $testRoot 'resolve'
    $versionlessInstall = Join-Path $resolveRoot 'Apps\Dubhe'
    New-Item -ItemType Directory -Path (Join-Path $versionlessInstall 'settings') -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $versionlessInstall '.portable'), '')
    [IO.File]::WriteAllText((Join-Path $versionlessInstall 'settings\settings.json'), '{}')

    $resolvedVersionless = Resolve-PortableTargetDirectory -TargetDirectory $versionlessInstall -PackageDirectoryName 'dubhe-0.1.0' -EnvironmentTarget ''
    Assert-Condition ($resolvedVersionless.DeploymentPath -eq $versionlessInstall) 'Existing versionless install directory must upgrade in-place.'
    Assert-Condition ($resolvedVersionless.SettingsSource -eq $versionlessInstall) 'Existing versionless install directory must preserve its own settings.'

    $parentOutput = Join-Path $resolveRoot 'ParentOutput'
    $existingChild = Join-Path $parentOutput 'dubhe-0.1.0'
    New-Item -ItemType Directory -Path (Join-Path $existingChild 'settings') -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $existingChild 'settings\settings.json'), '{}')

    $resolvedParent = Resolve-PortableTargetDirectory -TargetDirectory $parentOutput -PackageDirectoryName 'dubhe-0.1.0' -EnvironmentTarget ''
    Assert-Condition ($resolvedParent.DeploymentPath -eq $existingChild) 'Parent output directory should resolve to the child package directory.'
    Assert-Condition ($resolvedParent.SettingsSource -eq $existingChild) 'Parent output directory should discover existing child settings.'

    $resolvedEnv = Resolve-PortableTargetDirectory -TargetDirectory '' -PackageDirectoryName 'dubhe-0.1.0' -EnvironmentTarget $versionlessInstall
    Assert-Condition ($resolvedEnv.DeploymentPath -eq $versionlessInstall -and $resolvedEnv.DetectionSource -eq 'environment') 'DUBHE_PORTABLE_DIR fallback should resolve target.'

    $fakeDist = Join-Path $resolveRoot 'repo\dist'
    $runningLocal = Join-Path $fakeDist 'dubhe-0.1.0'
    $resolvedAuto = Resolve-PortableTargetDirectory `
        -TargetDirectory '' `
        -PackageDirectoryName 'dubhe-0.1.0' `
        -EnvironmentTarget '' `
        -RunningPortableDirectories @($runningLocal, $versionlessInstall) `
        -RepositoryDistRoot $fakeDist
    Assert-Condition ($resolvedAuto.DeploymentPath -eq $versionlessInstall -and $resolvedAuto.DetectionSource -eq 'running-external') 'Auto-detection should prefer the single external running portable Dubhe over repo dist.'

    # 3. End-to-end upgrade-portable.ps1 test (preserves state.json, custom settings, subdirectories, hidden files, atomic swap)
    $upgradeRoot = Join-Path $testRoot 'upgrade-e2e'
    $installParent = Join-Path $upgradeRoot 'install'
    $installDir = Join-Path $installParent 'dubhe-0.1.0'
    $installSettings = Join-Path $installDir 'settings'
    $installWorkspaces = Join-Path $installSettings 'workspaces'
    New-Item -ItemType Directory -Path $installWorkspaces -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $installDir '.portable'), '')
    [IO.File]::WriteAllText((Join-Path $installDir 'dubhe.exe'), 'old-exe')
    [IO.File]::WriteAllText((Join-Path $installDir 'dubhe-cli.exe'), 'old-cli')
    [IO.File]::WriteAllText((Join-Path $installSettings 'settings.json'), '{"warning.confirmOnClose":"never","tabLayout":"top","profiles":{"defaults":{"padding":"5"}}}')
    [IO.File]::WriteAllText((Join-Path $installSettings 'state.json'), '{"persistedWindowLayouts":[{"workspaceIds":["{11111111-1111-1111-1111-111111111111}"]}]}')
    [IO.File]::WriteAllText((Join-Path $installSettings 'usage-index-v1.json'), '{"entries":42}')
    [IO.File]::WriteAllText((Join-Path $installSettings '.enable-usage'), '1')
    [IO.File]::WriteAllText((Join-Path $installWorkspaces 'saved.json'), '{"name":"dev"}')

    $zipBuildRoot = Join-Path $upgradeRoot 'zip-src'
    $zipPackageDir = Join-Path $zipBuildRoot 'dubhe-0.1.0'
    New-Item -ItemType Directory -Path (Join-Path $zipPackageDir 'settings') -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $zipPackageDir '.portable'), '')
    [IO.File]::WriteAllText((Join-Path $zipPackageDir 'dubhe.exe'), 'new-exe-v2')
    [IO.File]::WriteAllText((Join-Path $zipPackageDir 'dubhe-cli.exe'), 'new-cli-v2')
    [IO.File]::WriteAllText((Join-Path $zipPackageDir 'settings\settings.json'), (New-PortableDefaultSettings))
    $fixtureZip = Join-Path $upgradeRoot 'dubhe_0.1.0_windows_x64.zip'
    & tar.exe -c --format=zip -f $fixtureZip -C $zipBuildRoot 'dubhe-0.1.0'
    Assert-Condition ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $fixtureZip -PathType Leaf)) 'Fixture portable ZIP should be created.'

    $upgradeScript = Join-Path $PSScriptRoot 'upgrade-portable.ps1'
    $upgradeResult = & $upgradeScript -ZipPath $fixtureZip -TargetDirectory $installDir -NoLaunch
    Assert-Condition ($upgradeResult.Deployment -eq $installDir) 'Upgrade should replace the target directory in-place.'
    Assert-Condition (([IO.File]::ReadAllText((Join-Path $installDir 'dubhe.exe'))) -eq 'new-exe-v2') 'dubhe.exe should be updated to the new payload.'
    Assert-Condition (([IO.File]::ReadAllText((Join-Path $installDir 'settings\state.json'))) -match '11111111-1111-1111-1111-111111111111') 'state.json must be preserved across upgrades.'
    Assert-Condition (([IO.File]::ReadAllText((Join-Path $installDir 'settings\usage-index-v1.json'))) -eq '{"entries":42}') 'usage-index-v1.json must be preserved across upgrades.'
    Assert-Condition (Test-Path -LiteralPath (Join-Path $installDir 'settings\.enable-usage') -PathType Leaf) 'Hidden files in settings/ must be preserved.'
    Assert-Condition (([IO.File]::ReadAllText((Join-Path $installDir 'settings\workspaces\saved.json'))) -eq '{"name":"dev"}') 'Subdirectories in settings/ must be preserved.'

    $upgradedSettings = [IO.File]::ReadAllText((Join-Path $installDir 'settings\settings.json')) | ConvertFrom-Json -AsHashtable
    Assert-Condition ($upgradedSettings['warning.confirmOnClose'] -eq 'never') 'Explicit user setting warning.confirmOnClose must be preserved.'
    Assert-Condition ($upgradedSettings['tabLayout'] -eq 'workspaceSidebar') 'Workspace sidebar layout should remain enabled.'
    Assert-Condition ($upgradedSettings['firstWindowPreference'] -eq 'persistedLayout') 'Persisted layout restoration should be enabled.'
    Assert-Condition ($upgradedSettings['profiles']['defaults']['padding'] -eq '5') 'Explicit profile overrides must be preserved.'
    Assert-Condition ($upgradedSettings['profiles']['defaults']['experimental.vimMode'] -eq $true) 'Default Vim mode should be added when missing.'

    $leftovers = @(Get-ChildItem -LiteralPath $installParent -Force | Where-Object { $_.Name -like '.*' })
    Assert-Condition ($leftovers.Count -eq 0) 'No temporary .staged or .backup directories should remain after upgrade.'

    # 4. Test-CurrentProcessInsideDirectory & Invoke-WithoutTerminalRuntimeEnv assertions
    $pwshDir = Split-Path -Path (Get-Process -Id $PID).Path -Parent
    Assert-Condition (Test-CurrentProcessInsideDirectory -Directories @($pwshDir)) 'Test-CurrentProcessInsideDirectory should detect the current pwsh directory.'
    Assert-Condition (-not (Test-CurrentProcessInsideDirectory -Directories @($installDir))) 'Test-CurrentProcessInsideDirectory should return false for unrelated directories.'

    $oldWtSession = $env:WT_SESSION
    $env:WT_SESSION = 'test-session-token'
    try
    {
        $seenInside = Invoke-WithoutTerminalRuntimeEnv { $env:WT_SESSION }
        Assert-Condition ([string]::IsNullOrEmpty($seenInside)) 'WT_SESSION should be cleared inside Invoke-WithoutTerminalRuntimeEnv.'
        Assert-Condition ($env:WT_SESSION -eq 'test-session-token') 'WT_SESSION should be restored after Invoke-WithoutTerminalRuntimeEnv.'
    }
    finally
    {
        if ($null -eq $oldWtSession) { Remove-Item Env:\WT_SESSION -ErrorAction SilentlyContinue } else { $env:WT_SESSION = $oldWtSession }
    }

    Write-Host "PASS: $assertions portable deployment migration & upgrade assertions"
}
finally
{
    $resolved = [IO.Path]::GetFullPath($testRoot)
    if (-not $resolved.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) { throw 'Refusing to clean an unexpected test path.' }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}

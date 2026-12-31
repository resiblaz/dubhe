[CmdletBinding()]
param(
    [ValidateSet('x64')]
    [string]$Platform = 'x64',

    [switch]$SkipPackageBuild,

    [switch]$SkipTestBuild,

    [switch]$SkipNativeTests,

    [switch]$SkipHookTests,

    [switch]$IncludeHookTests,

    [switch]$SkipBridgeTests,

    [string]$BaseRef = '',

    [switch]$SkipCliSmoke,

    [switch]$IncludeUiTests,

    [switch]$FastDev,

    [ValidateRange(0, 64)]
    [int]$MaxCpuCount = 0,

    [switch]$NormalPriority,

    [switch]$LowImpact,

    [switch]$SerialTests,

    [switch]$ForceRestore
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$configuration = 'Release'
$outputConfigDir = if ($FastDev) { 'Release-FastDev' } else { $configuration }
if ($FastDev)
{
    # FastDev is a fast no-LTCG dev/test build that skips full MSIX packaging and CLI smoke.
    $SkipPackageBuild = $true
    $SkipCliSmoke = $true
}
$openConsoleModule = Join-Path $repoRoot 'tools\OpenConsole.psm1'
$packageBuild = Join-Path $repoRoot 'tools\Deploy-LocalRelease.ps1'
$hookTests = Join-Path $repoRoot '.codex\hooks\test-workspace-history.ps1'
$bridgeTests = Join-Path $repoRoot 'tools\remote-bridge\test\bridge.test.mjs'
$localTestsDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\LocalTests_TerminalApp"
$testHostDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\TestHostApp"
$settingsTestDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_SettingsModel"
$controlTestDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_Control"
$coreTestDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_TerminalCore"
$appUnitTestDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_TerminalApp"
$wt = Join-Path $repoRoot "src\cascadia\CascadiaPackage\bin\$Platform\$configuration\dubhe-cli.exe"
$workspaceTestTargets = [System.Collections.Generic.List[string]]@(
    'Terminal\Tests\TerminalApp_LocalTests',
    'Terminal\Tests\SettingsModel_UnitTests',
    'Terminal\Tests\Control_UnitTests',
    'Terminal\Tests\UnitTests',
    'Terminal\Tests\TerminalApp_UnitTests')
if ($IncludeUiTests)
{
    $workspaceTestTargets.Insert(1, 'Terminal\Tests\TestHostApp')
}
$oldClMpCount = $env:CL_MPCount

function Resolve-BuildCpuCount
{
    param(
        [int]$Requested,
        [switch]$UseLowImpact
    )

    if ($Requested -gt 0)
    {
        return $Requested
    }

    if ($UseLowImpact)
    {
        $lowCount = [int][Math]::Floor([Environment]::ProcessorCount / 4)
        return [Math]::Clamp($lowCount, 2, 4)
    }

    # Balanced default (~50% logical threads, e.g. 8 of 16) leaves plenty of CPU headroom for other work.
    $defaultCount = [int][Math]::Floor([Environment]::ProcessorCount / 2)
    return [Math]::Clamp($defaultCount, 4, 8)
}

function Invoke-CheckedCommand
{
    param(
        [Parameter(Mandatory)]
        [string]$Executable,

        [Parameter(Mandatory)]
        [string[]]$Arguments
    )

    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0)
    {
        throw "Command failed with exit code $($LASTEXITCODE): $Executable $($Arguments -join ' ')"
    }
}

function Invoke-BuildCommand
{
    param(
        [Parameter(Mandatory)]
        [string]$Executable,

        [Parameter(Mandatory)]
        [string[]]$Arguments,

        [switch]$UseBelowNormalPriority
    )

    if (-not $UseBelowNormalPriority)
    {
        Invoke-CheckedCommand -Executable $Executable -Arguments $Arguments
        return
    }

    $currentProcess = [System.Diagnostics.Process]::GetCurrentProcess()
    $previousPriority = $currentProcess.PriorityClass
    $priorityChanged = $false
    try
    {
        if ($previousPriority -ne [System.Diagnostics.ProcessPriorityClass]::BelowNormal)
        {
            $currentProcess.PriorityClass = [System.Diagnostics.ProcessPriorityClass]::BelowNormal
            $priorityChanged = $true
        }
        Invoke-CheckedCommand -Executable $Executable -Arguments $Arguments
    }
    finally
    {
        if ($priorityChanged)
        {
            $currentProcess.PriorityClass = $previousPriority
        }
    }
}

function Invoke-ExpectedExitCode
{
    param(
        [Parameter(Mandatory)]
        [string]$Executable,

        [Parameter(Mandatory)]
        [string[]]$Arguments,

        [Parameter(Mandatory)]
        [int]$ExpectedExitCode,

        [int]$Attempts = 1,

        [int[]]$RetryExitCodes = @()
    )

    for ($attempt = 1; $attempt -le $Attempts; $attempt++)
    {
        & $Executable @Arguments
        $actualExitCode = $LASTEXITCODE
        if ($actualExitCode -eq $ExpectedExitCode)
        {
            return
        }
        if ($attempt -lt $Attempts -and $RetryExitCodes -contains $actualExitCode)
        {
            Write-Host "Retrying transient exit code $actualExitCode ($attempt/$Attempts): $Executable $($Arguments -join ' ')" -ForegroundColor Yellow
            Start-Sleep -Milliseconds 250
            continue
        }
        throw "Expected exit code $ExpectedExitCode but got ${actualExitCode}: $Executable $($Arguments -join ' ')"
    }
}

function Assert-PowerShellSyntax
{
    param([Parameter(Mandatory)][string[]]$Paths)

    foreach ($path in $Paths)
    {
        $tokens = $null
        $errors = $null
        [void][System.Management.Automation.Language.Parser]::ParseFile(
            $path,
            [ref]$tokens,
            [ref]$errors)
        if ($errors.Count -ne 0)
        {
            $messages = $errors | ForEach-Object { $_.Message }
            throw "PowerShell syntax validation failed for $($path): $($messages -join '; ')"
        }
    }
}

function Invoke-TaefSelection
{
    param(
        [Parameter(Mandatory)]
        [string]$Taef,

        [Parameter(Mandatory)]
        [string]$TestDll,

        [Parameter(Mandatory)]
        [string[]]$Patterns,

        [string]$Label
    )

    if ($Patterns.Count -eq 1 -and $Patterns[0] -eq '*')
    {
        $display = if ($Label) { $Label } else { '*' }
        Write-Host "TAEF: $display" -ForegroundColor Cyan
        Invoke-CheckedCommand -Executable $Taef -Arguments @($TestDll, '/name:*')
        return
    }

    foreach ($pattern in $Patterns)
    {
        if ($pattern -match "[\s']")
        {
            throw "TAEF pattern contains unsupported whitespace or quotes: $pattern"
        }
    }

    # Combine patterns into a single whitespace-free /select query so PowerShell passes it
    # verbatim to TE.exe without outer quotes and each test host only cold-starts once.
    $query = ($Patterns | ForEach-Object { "@Name='$_'" }) -join 'or'
    $display = if ($Label) { "$Label ($($Patterns.Count) patterns)" } else { $Patterns -join ', ' }
    Write-Host "TAEF: $display" -ForegroundColor Cyan
    Invoke-CheckedCommand -Executable $Taef -Arguments @($TestDll, "/select:$query")
}

function Invoke-TaefSelectionsParallel
{
    param(
        [Parameter(Mandatory)]
        [string]$Taef,

        [Parameter(Mandatory)]
        [hashtable[]]$Suites
    )

    if ($Suites.Count -eq 0)
    {
        return
    }

    $tempLogRoot = Join-Path ([System.IO.Path]::GetTempPath()) "dubhe-taef-parallel-$PID-$([DateTime]::UtcNow.Ticks)"
    New-Item -ItemType Directory -Path $tempLogRoot -Force | Out-Null
    $running = [System.Collections.Generic.List[hashtable]]::new()
    $swAll = [System.Diagnostics.Stopwatch]::StartNew()

    try
    {
        Write-Host "Running $($Suites.Count) headless TAEF suites in parallel..." -ForegroundColor Cyan
        $index = 0
        foreach ($suite in $Suites)
        {
            $index++
            $patternList = @($suite.Patterns)
            foreach ($pattern in $patternList)
            {
                if ($pattern -match "[\s']")
                {
                    throw "TAEF pattern contains unsupported whitespace or quotes: $pattern"
                }
            }

            $argString = if ($patternList.Count -eq 1 -and $patternList[0] -eq '*')
            {
                "`"$($suite.TestDll)`" /name:*"
            }
            else
            {
                $query = ($patternList | ForEach-Object { "@Name='$_'" }) -join 'or'
                "`"$($suite.TestDll)`" /select:$query"
            }

            $stdoutPath = Join-Path $tempLogRoot "suite-$index.out.log"
            $stderrPath = Join-Path $tempLogRoot "suite-$index.err.log"
            $proc = Start-Process -FilePath $Taef `
                -ArgumentList $argString `
                -WorkingDirectory $suite.WorkingDirectory `
                -RedirectStandardOutput $stdoutPath `
                -RedirectStandardError $stderrPath `
                -NoNewWindow `
                -PassThru

            $running.Add(@{
                Suite = $suite
                Process = $proc
                StdoutPath = $stdoutPath
                StderrPath = $stderrPath
                StartedAt = [DateTime]::UtcNow
            })
        }

        $failedSuites = [System.Collections.Generic.List[string]]::new()
        foreach ($entry in $running)
        {
            $entry.Process.WaitForExit()
            $exitCode = $entry.Process.ExitCode
            $label = $entry.Suite.Label
            $stdout = if (Test-Path -LiteralPath $entry.StdoutPath) { Get-Content -LiteralPath $entry.StdoutPath -Raw } else { '' }
            $stderr = if (Test-Path -LiteralPath $entry.StderrPath) { Get-Content -LiteralPath $entry.StderrPath -Raw } else { '' }
            $summaryLine = ($stdout -split "`r?`n" | Where-Object { $_ -match '^Summary:' } | Select-Object -Last 1)

            if ($exitCode -eq 0)
            {
                $summaryText = if ($summaryLine) { $summaryLine.Trim() } else { 'Passed' }
                Write-Host "  [PASS] $label -> $summaryText" -ForegroundColor Green
            }
            else
            {
                Write-Host "  [FAIL] $label (exit=$exitCode)" -ForegroundColor Red
                if ($stdout) { Write-Host $stdout }
                if ($stderr) { Write-Host $stderr -ForegroundColor Red }
                $failedSuites.Add("$label (exit=$exitCode)")
            }
        }

        $swAll.Stop()
        Write-Host ("Parallel headless TAEF finished in {0:F1}s." -f $swAll.Elapsed.TotalSeconds) -ForegroundColor DarkCyan

        if ($failedSuites.Count -gt 0)
        {
            throw "Parallel TAEF suites failed: $($failedSuites -join '; ')"
        }
    }
    finally
    {
        foreach ($entry in $running)
        {
            if ($entry.Process -and -not $entry.Process.HasExited)
            {
                try { $entry.Process.Kill($true) } catch {}
            }
        }
        Remove-Item -LiteralPath $tempLogRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Push-Location $repoRoot
try
{
    Write-Host 'Running static release checks...' -ForegroundColor Cyan
    $git = (Get-Command git.exe -ErrorAction Stop).Source
    Invoke-CheckedCommand -Executable $git -Arguments @('-c', 'core.whitespace=cr-at-eol', 'diff', '--check')
    Invoke-CheckedCommand -Executable $git -Arguments @('-c', 'core.whitespace=cr-at-eol', 'diff', '--cached', '--check')
    if (-not [string]::IsNullOrWhiteSpace($BaseRef))
    {
        $mergeBase = (& $git merge-base $BaseRef HEAD) | Select-Object -First 1
        if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($mergeBase))
        {
            throw "Failed to resolve merge-base for BaseRef '$BaseRef'."
        }
        Invoke-CheckedCommand -Executable $git -Arguments @('-c', 'core.whitespace=cr-at-eol', 'diff', '--check', "$mergeBase..HEAD")
    }

    $normalNumstat = (& $git diff --numstat -- .) -join [Environment]::NewLine
    $eolIgnoredNumstat = (& $git diff --ignore-space-at-eol --numstat -- .) -join [Environment]::NewLine
    if ($LASTEXITCODE -ne 0 -or $normalNumstat -ne $eolIgnoredNumstat)
    {
        throw 'The worktree contains EOL-only changes.'
    }

    $legacyHooksJson = Join-Path $repoRoot '.codex\hooks.json'
    if (Test-Path -LiteralPath $legacyHooksJson -PathType Leaf)
    {
        Get-Content -LiteralPath $legacyHooksJson -Raw |
            ConvertFrom-Json -AsHashtable |
            Out-Null
    }
    Get-Content -LiteralPath (Join-Path $repoRoot 'doc\cascadia\profiles.schema.json') -Raw |
        ConvertFrom-Json -AsHashtable |
        Out-Null
    Get-Content -LiteralPath (Join-Path $repoRoot 'doc\specs\workspace-automation-contract.json') -Raw |
        ConvertFrom-Json -AsHashtable |
        Out-Null

    foreach ($project in @(
            'src\cascadia\TerminalApp\TerminalAppLib.vcxproj',
            'src\cascadia\TerminalApp\dll\TerminalApp.vcxproj',
            'src\cascadia\LocalTests_TerminalApp\TerminalApp.LocalTests.vcxproj',
            'src\cascadia\LocalTests_TerminalApp\TestHostApp\TestHostApp.vcxproj',
            'src\cascadia\UnitTests_SettingsModel\SettingsModel.UnitTests.vcxproj',
            'src\cascadia\ut_app\TerminalApp.UnitTests.vcxproj'))
    {
        [xml](Get-Content -LiteralPath (Join-Path $repoRoot $project) -Raw) | Out-Null
    }

    $psPaths = [System.Collections.Generic.List[string]]@(
        $packageBuild,
        (Join-Path $repoRoot 'tools\deploy\build-all-release.ps1'),
        (Join-Path $repoRoot 'tools\deploy\build-portable-release.ps1'),
        (Join-Path $repoRoot 'tools\deploy\upgrade-portable.ps1'),
        (Join-Path $repoRoot 'tools\deploy\PortableSettings.ps1'),
        (Join-Path $repoRoot 'tools\deploy\PortableDeployment.ps1'),
        (Join-Path $repoRoot 'tools\deploy\test-portable-deployment.ps1'),
        (Join-Path $repoRoot 'tools\deploy\test-portable-settings.ps1'),
        (Join-Path $repoRoot 'tools\deploy\GitHubRelease.ps1'),
        (Join-Path $repoRoot 'tools\deploy\prepare-github-release.ps1'),
        (Join-Path $repoRoot 'tools\deploy\publish-github-release.ps1'),
        (Join-Path $repoRoot 'tools\deploy\test-github-release.ps1'),
        (Join-Path $repoRoot 'tools\deploy\test-fast.ps1'),
        (Join-Path $repoRoot 'tools\deploy\configure-defender-exclusions.ps1'),
        (Join-Path $repoRoot 'tools\remote-bridge\Start-WinmuxBridge.ps1'),
        $PSCommandPath)
    foreach ($legacyHookScript in @(
            (Join-Path $repoRoot '.codex\hooks\workspace-history.ps1'),
            (Join-Path $repoRoot '.codex\hooks\install-workspace-history.ps1'),
            (Join-Path $repoRoot '.codex\hooks\uninstall-workspace-history.ps1'),
            $hookTests))
    {
        if (Test-Path -LiteralPath $legacyHookScript -PathType Leaf)
        {
            $psPaths.Add($legacyHookScript)
        }
    }
    Assert-PowerShellSyntax -Paths $psPaths.ToArray()

    Invoke-CheckedCommand -Executable (Get-Command pwsh.exe -ErrorAction Stop).Source -Arguments @(
        '-NoLogo', '-NoProfile', '-File', (Join-Path $repoRoot 'tools\deploy\test-portable-settings.ps1'))
    Invoke-CheckedCommand -Executable (Get-Command pwsh.exe -ErrorAction Stop).Source -Arguments @(
        '-NoLogo', '-NoProfile', '-File', (Join-Path $repoRoot 'tools\deploy\test-portable-deployment.ps1'))
    Invoke-CheckedCommand -Executable (Get-Command pwsh.exe -ErrorAction Stop).Source -Arguments @(
        '-NoLogo', '-NoProfile', '-File', (Join-Path $repoRoot 'tools\deploy\test-github-release.ps1'))

    if (-not $SkipBridgeTests -and (Test-Path -LiteralPath $bridgeTests -PathType Leaf))
    {
        $node = Get-Command node -ErrorAction SilentlyContinue
        if (-not $node)
        {
            throw 'Node.js is required to run Remote Bridge tests (pass -SkipBridgeTests to skip).'
        }
        Write-Host 'Running Remote Bridge tests...' -ForegroundColor Cyan
        Invoke-CheckedCommand -Executable $node.Source -Arguments @('--test', $bridgeTests)
    }

    if (-not $SkipHookTests -and (Test-Path -LiteralPath $hookTests -PathType Leaf))
    {
        $hookChanges = @(& $git status --porcelain -- '.codex/hooks' '.codex/hooks.json')
        if ($LASTEXITCODE -ne 0)
        {
            throw 'Failed to inspect .codex/hooks git status.'
        }

        if ($IncludeHookTests -or $hookChanges.Count -gt 0)
        {
            Write-Host 'Running durable Hook tests...' -ForegroundColor Cyan
            Invoke-CheckedCommand -Executable (Get-Command pwsh.exe -ErrorAction Stop).Source -Arguments @(
                '-NoLogo',
                '-NoProfile',
                '-File',
                $hookTests)
        }
        else
        {
            Write-Host 'Skipping durable Hook tests (no .codex/hooks changes; pass -IncludeHookTests to run).' -ForegroundColor DarkCyan
        }
    }

    if (-not $SkipPackageBuild)
    {
        $buildArguments = [System.Collections.Generic.List[string]]@(
            '-NoLogo',
            '-NoProfile',
            '-File',
            $packageBuild,
            '-Platform',
            $Platform,
            '-BuildOnly')
        if ($MaxCpuCount -gt 0)
        {
            $buildArguments.Add('-MaxCpuCount')
            $buildArguments.Add("$MaxCpuCount")
        }
        if ($NormalPriority)
        {
            $buildArguments.Add('-NormalPriority')
        }
        if ($LowImpact)
        {
            $buildArguments.Add('-LowImpact')
        }
        if ($ForceRestore)
        {
            $buildArguments.Add('-ForceRestore')
        }
        if (-not $SkipTestBuild)
        {
            Write-Host 'Building the unified Release/MSIX and native-test graph...' -ForegroundColor Cyan
            $buildArguments.Add('-IncludeWorkspaceTests')
            if ($IncludeUiTests)
            {
                $buildArguments.Add('-IncludeUiTests')
            }
        }
        else
        {
            Write-Host 'Building the Release/MSIX package...' -ForegroundColor Cyan
        }

        Invoke-CheckedCommand -Executable (Get-Command pwsh.exe -ErrorAction Stop).Source -Arguments $buildArguments
    }

    if (-not $SkipTestBuild -or -not $SkipNativeTests)
    {
        Import-Module $openConsoleModule -Force
        Set-MsbuildDevEnvironment -Prerelease
    }

    if ($SkipPackageBuild -and -not $SkipTestBuild)
    {
        $useBelowNormal = [bool]$LowImpact -and -not [bool]$NormalPriority
        $resolvedMaxCpuCount = Resolve-BuildCpuCount -Requested $MaxCpuCount -UseLowImpact:$LowImpact
        $priorityLabel = if ($useBelowNormal) { 'BelowNormal' } else { 'Normal' }
        $modeLabel = if ($FastDev) { 'FastDev (no-LTCG, incremental)' } else { 'Release' }
        Write-Host "Building Workspace/History native tests [$modeLabel] (jobs=$resolvedMaxCpuCount, priority=$priorityLabel)..." -ForegroundColor Cyan
        $env:CL_MPCount = "$resolvedMaxCpuCount"
        $msbuild = (Get-Command msbuild.exe -ErrorAction Stop).Source
        $buildArguments = [System.Collections.Generic.List[string]]@(
            (Join-Path $repoRoot 'OpenConsole.slnx'),
            "/t:$($workspaceTestTargets -join ';')",
            "/p:Configuration=$configuration",
            "/p:Platform=$Platform",
            '/p:WindowsTerminalBranding=Dev',
            '/p:AppxPackageSigningEnabled=false',
            '/p:AppxBundle=Never',
            '/p:AppxSymbolPackageEnabled=false',
            '/p:UseMultiToolTask=true',
            '/p:EnforceProcessCountAcrossBuilds=true',
            "/m:$resolvedMaxCpuCount",
            '/nologo',
            '/verbosity:minimal')
        if ($FastDev)
        {
            $buildArguments.Add('/p:DubheFastDev=true')
        }
        Invoke-BuildCommand -Executable $msbuild -Arguments $buildArguments.ToArray() -UseBelowNormalPriority:$useBelowNormal
    }

    if (-not $SkipNativeTests)
    {
        $headlessLocalTests = Join-Path $localTestsDirectory 'TerminalApp.LocalTests.dll'
        $terminalAppTests = Join-Path $testHostDirectory 'TerminalApp.LocalTests.dll'
        $settingsTests = Join-Path $settingsTestDirectory 'SettingsModel.Unit.Tests.dll'
        $controlTests = Join-Path $controlTestDirectory 'Control.Unit.Tests.dll'
        $coreTests = Join-Path $coreTestDirectory 'Terminal.Core.Unit.Tests.dll'
        $appUnitTests = Join-Path $appUnitTestDirectory 'Terminal.App.Unit.Tests.dll'
        $taef = @(
            (Join-Path $settingsTestDirectory 'TE.exe'),
            (Join-Path $testHostDirectory 'TE.exe'),
            (Get-ChildItem -LiteralPath (Join-Path $repoRoot 'packages') -Recurse -Filter 'TE.exe' -File |
                Where-Object { $_.FullName -match '\\Binaries\\x64\\TE\.exe$' } |
                Select-Object -First 1 -ExpandProperty FullName)
        ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1

        if (-not $taef -or
            -not (Test-Path -LiteralPath $headlessLocalTests -PathType Leaf) -or
            ($IncludeUiTests -and -not (Test-Path -LiteralPath $terminalAppTests -PathType Leaf)) -or
            -not (Test-Path -LiteralPath $settingsTests -PathType Leaf) -or
            -not (Test-Path -LiteralPath $controlTests -PathType Leaf) -or
            -not (Test-Path -LiteralPath $coreTests -PathType Leaf) -or
            -not (Test-Path -LiteralPath $appUnitTests -PathType Leaf))
        {
            throw 'Native test outputs are missing. Run without -SkipTestBuild.'
        }

        $headlessSuites = @(
            @{
                WorkingDirectory = $localTestsDirectory
                TestDll = $headlessLocalTests
                Label = 'TerminalApp.LocalTests (headless)'
                Patterns = @('*WorkspaceGitMetadataTests*', '*AgyAccountSwitchTests*')
            },
            @{
                WorkingDirectory = $settingsTestDirectory
                TestDll = $settingsTests
                Label = 'SettingsModel.Unit.Tests'
                Patterns = @(
                    '*ApplicationStateTests*',
                    '*WorkspaceSnapshotStoreTests*',
                    '*WorkspaceSnapshotExchangeTests*',
                    '*WorkspaceCommandlineTests*',
                    '*WorkspaceActionsCanBeCustomized*',
                    '*DefaultWorkspaceSurfaceBindings*',
                    '*PortableInitialSettings*',
                    '*VimModeSettings*',
                    '*VimModeEntryBindings*',
                    '*AgentHistoryRetentionSettings*',
                    '*AutoResumeAgentSessionsSetting*',
                    '*ProxySettingsDeserialization*')
            },
            @{
                WorkingDirectory = $controlTestDirectory
                TestDll = $controlTests
                Label = 'Control.Unit.Tests (Winmux Vim)'
                Patterns = @('*VimModeTests*')
            },
            @{
                WorkingDirectory = $coreTestDirectory
                TestDll = $coreTests
                Label = 'Terminal.Core.Unit.Tests'
                Patterns = @('*SelectionTest*', '*TerminalApiTest*')
            },
            @{
                WorkingDirectory = $appUnitTestDirectory
                TestDll = $appUnitTests
                Label = 'Terminal.App.Unit.Tests (Winmux)'
                Patterns = @('*DesktopNotificationTests*', '*Workspace*')
            }
        )

        if ($SerialTests)
        {
            foreach ($suite in $headlessSuites)
            {
                Push-Location $suite.WorkingDirectory
                try
                {
                    Invoke-TaefSelection -Taef $taef -TestDll $suite.TestDll -Label $suite.Label -Patterns $suite.Patterns
                }
                finally
                {
                    Pop-Location
                }
            }
        }
        else
        {
            Invoke-TaefSelectionsParallel -Taef $taef -Suites $headlessSuites
        }

        if ($IncludeUiTests)
        {
            Push-Location $testHostDirectory
            try
            {
                Invoke-TaefSelection -Taef $taef -TestDll $terminalAppTests -Label 'TerminalApp.LocalTests (UWP TestHostApp)' -Patterns @(
                    '*WorkspaceSidebar*',
                    '*AgyAccountsPage*',
                    '*WorkspaceSurfaceShortcutActions*',
                    '*WorkspaceSurfaceTabBar*',
                    '*WorkspaceSwitchShortcutActions*',
                    '*WorkspaceSwitchStartupActions*',
                    '*WorkspaceNumber*',
                    '*TabTests*WorkspaceAutomation*',
                    '*TabTests*WorkspaceVimMode*',
                    '*TabTests*WorkspaceNames*',
                    '*WorkspaceWorkingDirectory*',
                    '*WorkspaceClosingTerminals*',
                    '*TabTests*WorkspaceSnapshot*',
                    '*WorkspaceNotification*',
                    '*PaneAttentionState*',
                    '*WorkspaceLayoutPersistsMetadata*',
                    '*WorkspaceAgent*',
                    '*WorkspaceProxy*')
            }
            finally
            {
                Pop-Location
            }
        }
        else
        {
            Write-Host 'Skipping UWP TestHostApp UI tests in default headless mode (pass -IncludeUiTests to run them).' -ForegroundColor Yellow
        }
    }

    if (-not $SkipCliSmoke)
    {
        if (-not (Test-Path -LiteralPath $wt -PathType Leaf))
        {
            throw "Release workspace CLI is missing: $wt. Run without -SkipPackageBuild."
        }

        Write-Host 'Running dubhe-cli workspace CLI smoke tests...' -ForegroundColor Cyan
        $missingSnapshot = '11111111-1111-1111-1111-111111111111'
        $exportPath = Join-Path ([System.IO.Path]::GetTempPath()) "wt-workspace-release-gate-$PID.wtworkspace.json"
        if (Test-Path -LiteralPath $exportPath)
        {
            Remove-Item -LiteralPath $exportPath -Force
        }
        try
        {
            Invoke-ExpectedExitCode -Executable $wt -Arguments @('workspace', 'invalid') -ExpectedExitCode 2
            Invoke-ExpectedExitCode -Executable $wt -Arguments @('workspace', 'list') -ExpectedExitCode 0 -Attempts 20 -RetryExitCodes @(8)
            Invoke-ExpectedExitCode -Executable $wt -Arguments @('workspace', 'open', $missingSnapshot) -ExpectedExitCode 3
            Invoke-ExpectedExitCode -Executable $wt -Arguments @('workspace', 'export', $missingSnapshot, $exportPath) -ExpectedExitCode 3
            if (Test-Path -LiteralPath $exportPath)
            {
                throw 'A failed export unexpectedly created an output file.'
            }
        }
        finally
        {
            if (Test-Path -LiteralPath $exportPath)
            {
                Remove-Item -LiteralPath $exportPath -Force
            }
        }
    }

    if ($IncludeUiTests)
    {
        Write-Host 'Workspace release gate passed. Manual Narrator/DPI acceptance remains separate.' -ForegroundColor Green
    }
    else
    {
        Write-Host 'Workspace headless gate passed. Pass -IncludeUiTests to also run UWP TestHostApp UI tests.' -ForegroundColor Green
    }
}
finally
{
    $env:CL_MPCount = $oldClMpCount
    Pop-Location
}

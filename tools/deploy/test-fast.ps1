[CmdletBinding()]
param(
    [ValidateSet('auto', 'app', 'local', 'ui', 'settings', 'control', 'core', 'bridge', 'all')]
    [string[]]$Scope = @('auto'),

    [string]$Filter = '',

    [switch]$IncludeUiTests,

    [switch]$Release,

    [switch]$WithSymbols,

    [switch]$Quick,

    [switch]$NoBuild,

    [ValidateRange(0, 64)]
    [int]$MaxCpuCount = 0,

    [switch]$LowImpact,

    [switch]$SerialTests,

    [ValidateSet('x64')]
    [string]$Platform = 'x64'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$swTotal = [System.Diagnostics.Stopwatch]::StartNew()
$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$configuration = 'Release'
$useFastDev = -not [bool]$Release
$outputConfigDir = if ($useFastDev) { 'Release-FastDev' } else { $configuration }
$openConsoleModule = Join-Path $repoRoot 'tools\OpenConsole.psm1'
$solution = Join-Path $repoRoot 'OpenConsole.slnx'
$bridgeTests = Join-Path $repoRoot 'tools\remote-bridge\test\bridge.test.mjs'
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

function Resolve-FastMsBuildPath
{
    $existing = Get-Command msbuild.exe -ErrorAction SilentlyContinue
    if ($existing)
    {
        return $existing.Source
    }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf)
    {
        $found = & $vswhere -prerelease -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\amd64\MSBuild.exe' 2>$null | Select-Object -First 1
        if ($found -and (Test-Path -LiteralPath $found -PathType Leaf))
        {
            return $found
        }
    }

    Import-Module $openConsoleModule -Force
    Set-MsbuildDevEnvironment -Prerelease
    return (Get-Command msbuild.exe -ErrorAction Stop).Source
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
        & $Executable @Arguments
        if ($LASTEXITCODE -ne 0)
        {
            throw "Command failed with exit code $($LASTEXITCODE): $Executable"
        }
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
        & $Executable @Arguments
        if ($LASTEXITCODE -ne 0)
        {
            throw "Command failed with exit code $($LASTEXITCODE): $Executable"
        }
    }
    finally
    {
        if ($priorityChanged)
        {
            $currentProcess.PriorityClass = $previousPriority
        }
    }
}

function Resolve-AutoScopes
{
    param(
        [Parameter(Mandatory)]
        [string]$RepoRoot,
        [switch]$AllowUi
    )

    $git = Get-Command git.exe -ErrorAction SilentlyContinue
    $changed = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)

    if ($git)
    {
        $statusLines = @(& $git.Source -C $RepoRoot status --porcelain 2>$null)
        foreach ($line in $statusLines)
        {
            if ($line.Length -ge 4)
            {
                $pathPart = $line.Substring(3).Trim()
                if ($pathPart -match ' -> (.+)$')
                {
                    $pathPart = $Matches[1].Trim()
                }
                if ($pathPart)
                {
                    [void]$changed.Add(($pathPart -replace '\\', '/'))
                }
            }
        }

        if ($changed.Count -eq 0)
        {
            $headFiles = @(& $git.Source -C $RepoRoot diff-tree --no-commit-id --name-only -r HEAD 2>$null)
            foreach ($f in $headFiles)
            {
                if ($f -and $f.Trim())
                {
                    [void]$changed.Add(($f.Trim() -replace '\\', '/'))
                }
            }
        }
    }

    $selected = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($f in $changed)
    {
        if ($f -like 'tools/remote-bridge/*')
        {
            [void]$selected.Add('bridge')
        }
        elseif ($f -like 'src/cascadia/ut_app/*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceUsageInspector*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceSidebarTreeModel*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceAutomation*')
        {
            [void]$selected.Add('app')
        }
        elseif ($f -like 'src/cascadia/LocalTests_TerminalApp/TabTests*' -or
                $f -like 'src/cascadia/TerminalApp/*.xaml' -or
                $f -like 'src/cascadia/TerminalApp/TerminalPage*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceSidebar*' -or
                $f -like 'src/cascadia/TerminalApp/AgyAccountsPage*')
        {
            [void]$selected.Add('local')
            if ($AllowUi)
            {
                [void]$selected.Add('ui')
            }
        }
        elseif ($f -like 'src/cascadia/LocalTests_TerminalApp/*' -or
                $f -like 'src/cascadia/TerminalApp/AgyAccount*' -or
                $f -like 'src/cascadia/TerminalApp/AgyQuota*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceLiveQuota*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceProxyConfig*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceAgentResume*' -or
                $f -like 'src/cascadia/TerminalApp/WorkspaceGitMetadata*')
        {
            [void]$selected.Add('local')
        }
        elseif ($f -like 'src/cascadia/TerminalApp/*')
        {
            [void]$selected.Add('app')
            [void]$selected.Add('local')
            if ($AllowUi)
            {
                [void]$selected.Add('ui')
            }
        }
        elseif ($f -like 'src/cascadia/TerminalSettingsModel/*' -or
                $f -like 'src/cascadia/UnitTests_SettingsModel/*')
        {
            [void]$selected.Add('settings')
        }
        elseif ($f -like 'src/cascadia/TerminalControl/*' -or
                $f -like 'src/cascadia/UnitTests_Control/*')
        {
            [void]$selected.Add('control')
        }
        elseif ($f -like 'src/buffer/*' -or
                $f -like 'src/terminal/*' -or
                $f -like 'src/cascadia/TerminalCore/*' -or
                $f -like 'src/cascadia/UnitTests_TerminalCore/*')
        {
            [void]$selected.Add('core')
        }
    }

    if ($selected.Count -eq 0)
    {
        [void]$selected.Add('app')
        [void]$selected.Add('local')
    }

    return @($selected)
}

function Invoke-TaefSuites
{
    param(
        [Parameter(Mandatory)]
        [hashtable[]]$Suites,

        [switch]$RunSerial
    )

    if ($Suites.Count -eq 0)
    {
        return
    }

    if ($RunSerial -or $Suites.Count -eq 1)
    {
        foreach ($suite in $Suites)
        {
            $patternList = @($suite.Patterns)
            foreach ($pattern in $patternList)
            {
                if ($pattern -match "[\s']")
                {
                    throw "TAEF pattern contains unsupported whitespace or quotes: $pattern"
                }
            }
            $taefArgs = if ($patternList.Count -eq 1 -and $patternList[0] -eq '*')
            {
                @($suite.TestDll, '/name:*')
            }
            else
            {
                $query = ($patternList | ForEach-Object { "@Name='$_'" }) -join 'or'
                @($suite.TestDll, "/select:$query")
            }

            Write-Host "TAEF: $($suite.Label)" -ForegroundColor Cyan
            Push-Location $suite.WorkingDirectory
            try
            {
                & $suite.Runner @taefArgs
                if ($LASTEXITCODE -ne 0)
                {
                    throw "TAEF failed ($($suite.Label), exit=$LASTEXITCODE)"
                }
            }
            finally
            {
                Pop-Location
            }
        }
        return
    }

    $tempLogRoot = Join-Path ([System.IO.Path]::GetTempPath()) "dubhe-fast-taef-$PID-$([DateTime]::UtcNow.Ticks)"
    New-Item -ItemType Directory -Path $tempLogRoot -Force | Out-Null
    $running = [System.Collections.Generic.List[hashtable]]::new()

    try
    {
        Write-Host "Running $($Suites.Count) headless TAEF suites in parallel..." -ForegroundColor Cyan
        $idx = 0
        foreach ($suite in $Suites)
        {
            $idx++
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

            $stdoutPath = Join-Path $tempLogRoot "suite-$idx.out.log"
            $stderrPath = Join-Path $tempLogRoot "suite-$idx.err.log"
            $proc = Start-Process -FilePath $suite.Runner `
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
            })
        }

        $failed = [System.Collections.Generic.List[string]]::new()
        foreach ($entry in $running)
        {
            $entry.Process.WaitForExit()
            $exitCode = $entry.Process.ExitCode
            $stdout = if (Test-Path -LiteralPath $entry.StdoutPath) { Get-Content -LiteralPath $entry.StdoutPath -Raw } else { '' }
            $stderr = if (Test-Path -LiteralPath $entry.StderrPath) { Get-Content -LiteralPath $entry.StderrPath -Raw } else { '' }
            $summaryLine = ($stdout -split "`r?`n" | Where-Object { $_ -match '^Summary:' } | Select-Object -Last 1)

            if ($exitCode -eq 0)
            {
                $summaryText = if ($summaryLine) { $summaryLine.Trim() } else { 'Passed' }
                Write-Host "  [PASS] $($entry.Suite.Label) -> $summaryText" -ForegroundColor Green
            }
            else
            {
                Write-Host "  [FAIL] $($entry.Suite.Label) (exit=$exitCode)" -ForegroundColor Red
                if ($stdout) { Write-Host $stdout }
                if ($stderr) { Write-Host $stderr -ForegroundColor Red }
                $failed.Add("$($entry.Suite.Label) (exit=$exitCode)")
            }
        }

        if ($failed.Count -gt 0)
        {
            throw "Parallel TAEF suites failed: $($failed -join '; ')"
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
    $resolvedScopes = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($s in $Scope)
    {
        if ($s -eq 'auto')
        {
            foreach ($autoScope in (Resolve-AutoScopes -RepoRoot $repoRoot -AllowUi:$IncludeUiTests))
            {
                [void]$resolvedScopes.Add($autoScope)
            }
        }
        elseif ($s -eq 'all')
        {
            foreach ($allScope in @('bridge', 'app', 'local', 'settings', 'control', 'core'))
            {
                [void]$resolvedScopes.Add($allScope)
            }
            if ($IncludeUiTests)
            {
                [void]$resolvedScopes.Add('ui')
            }
        }
        else
        {
            [void]$resolvedScopes.Add($s)
        }
    }
    if ($IncludeUiTests -and -not $resolvedScopes.Contains('ui'))
    {
        [void]$resolvedScopes.Add('ui')
    }

    $scopeList = @($resolvedScopes | Sort-Object)
    $modeLabel = if ($useFastDev) { 'FastDev (no-LTCG, incremental, 3-locale PRI)' } else { 'Release' }
    Write-Host "Fast inner-loop [$modeLabel] | scopes: $($scopeList -join ', ')" -ForegroundColor Cyan

    $suiteCatalog = @{
        app = @{
            Target = 'Terminal\Tests\TerminalApp_UnitTests'
            WorkingDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_TerminalApp"
            TestDll = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_TerminalApp\Terminal.App.Unit.Tests.dll"
            Label = 'Terminal.App.Unit.Tests'
            Patterns = @('*DesktopNotificationTests*', '*Workspace*')
        }
        local = @{
            Target = 'Terminal\Tests\TerminalApp_LocalTests'
            WorkingDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\LocalTests_TerminalApp"
            TestDll = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\LocalTests_TerminalApp\TerminalApp.LocalTests.dll"
            Label = 'TerminalApp.LocalTests (headless)'
            Patterns = @('*WorkspaceGitMetadataTests*', '*AgyAccountSwitchTests*')
        }
        ui = @{
            Target = 'Terminal\Tests\TestHostApp'
            ExtraTargets = @('Terminal\Tests\TerminalApp_LocalTests')
            WorkingDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\TestHostApp"
            TestDll = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\TestHostApp\TerminalApp.LocalTests.dll"
            Label = 'TerminalApp.LocalTests (UWP TestHostApp)'
            Patterns = @(
                '*WorkspaceSidebar*',
                '*AgyAccountsPage*',
                '*WorkspaceSurfaceShortcutActions*',
                '*WorkspaceSurfaceTabBar*',
                '*WorkspaceQuickJumpPalette*',
                '*VerifyCommandPaletteTabSwitcherOrder*',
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
        settings = @{
            Target = 'Terminal\Tests\SettingsModel_UnitTests'
            WorkingDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_SettingsModel"
            TestDll = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_SettingsModel\SettingsModel.Unit.Tests.dll"
            Label = 'SettingsModel.Unit.Tests'
            Patterns = @(
                '*ApplicationStateTests*',
                '*WorkspaceSnapshotStoreTests*',
                '*WorkspaceSnapshotExchangeTests*',
                '*WorkspaceCommandlineTests*',
                '*WorkspaceActionsCanBeCustomized*',
                '*DefaultWorkspaceSurfaceBindings*',
                '*TestToggleCommandPaletteArgs*',
                '*PortableInitialSettings*',
                '*VimModeSettings*',
                '*VimModeEntryBindings*',
                '*AgentHistoryRetentionSettings*',
                '*AutoResumeAgentSessionsSetting*',
                '*ProxySettingsDeserialization*')
        }
        control = @{
            Target = 'Terminal\Tests\Control_UnitTests'
            WorkingDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_Control"
            TestDll = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_Control\Control.Unit.Tests.dll"
            Label = 'Control.Unit.Tests'
            Patterns = @('*VimModeTests*', '*TestQuickJumpPrompt*')
        }
        core = @{
            Target = 'Terminal\Tests\UnitTests'
            WorkingDirectory = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_TerminalCore"
            TestDll = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_TerminalCore\Terminal.Core.Unit.Tests.dll"
            Label = 'Terminal.Core.Unit.Tests'
            Patterns = @('*SelectionTest*', '*TerminalApiTest*')
        }
    }

    $nativeScopes = @($scopeList | Where-Object { $_ -ne 'bridge' })
    $buildSeconds = 0.0
    $testSeconds = 0.0

    if ($resolvedScopes.Contains('bridge') -and (Test-Path -LiteralPath $bridgeTests -PathType Leaf))
    {
        $swBridge = [System.Diagnostics.Stopwatch]::StartNew()
        $node = Get-Command node -ErrorAction Stop
        Write-Host 'Running Remote Bridge tests...' -ForegroundColor Cyan
        & $node.Source --test $bridgeTests
        if ($LASTEXITCODE -ne 0)
        {
            throw "Remote Bridge tests failed (exit=$LASTEXITCODE)"
        }
        $swBridge.Stop()
        $testSeconds += $swBridge.Elapsed.TotalSeconds
    }

    if ($nativeScopes.Count -gt 0)
    {
        $targets = [System.Collections.Generic.List[string]]::new()
        foreach ($ns in $nativeScopes)
        {
            $meta = $suiteCatalog[$ns]
            if ($meta.ContainsKey('ExtraTargets'))
            {
                foreach ($et in $meta.ExtraTargets)
                {
                    if (-not $targets.Contains($et)) { $targets.Add($et) }
                }
            }
            if (-not $targets.Contains($meta.Target))
            {
                $targets.Add($meta.Target)
            }
        }

        if (-not $NoBuild)
        {
            $swBuild = [System.Diagnostics.Stopwatch]::StartNew()
            $msbuild = Resolve-FastMsBuildPath

            $useQuickProjects = $false
            $quickProjectFiles = [System.Collections.Generic.List[string]]::new()
            if ($Quick -and $useFastDev)
            {
                $sentinelLib = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\ConTypes.lib"
                $sentinelModel = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\Microsoft.Terminal.Settings.Model\Microsoft.Terminal.Settings.Model.dll"
                $sentinelEditor = Join-Path $repoRoot "bin\$Platform\$outputConfigDir\Microsoft.Terminal.Settings.Editor\Microsoft.Terminal.Settings.Editor.dll"
                $quickOnlyTerminalApp = (@($nativeScopes | Where-Object { $_ -notin @('app', 'local') })).Count -eq 0
                if ($quickOnlyTerminalApp -and
                    (Test-Path -LiteralPath $sentinelLib -PathType Leaf) -and
                    (Test-Path -LiteralPath $sentinelModel -PathType Leaf) -and
                    (Test-Path -LiteralPath $sentinelEditor -PathType Leaf))
                {
                    $useQuickProjects = $true
                    $quickProjectFiles.Add((Join-Path $repoRoot 'src\cascadia\TerminalApp\TerminalAppLib.vcxproj'))
                    if ($nativeScopes -contains 'app')
                    {
                        $quickProjectFiles.Add((Join-Path $repoRoot 'src\cascadia\ut_app\TerminalApp.UnitTests.vcxproj'))
                    }
                    if ($nativeScopes -contains 'local')
                    {
                        $quickProjectFiles.Add((Join-Path $repoRoot 'src\cascadia\LocalTests_TerminalApp\TerminalApp.LocalTests.vcxproj'))
                    }
                }
                else
                {
                    Write-Host 'Quick mode requires warm FastDev upstream outputs and app/local scopes; using full solution graph...' -ForegroundColor Yellow
                }
            }

            $resolvedMaxCpuCount = Resolve-BuildCpuCount -Requested $MaxCpuCount -UseLowImpact:$LowImpact
            $priorityLabel = if ($LowImpact) { 'BelowNormal' } else { 'Normal' }
            $env:CL_MPCount = "$resolvedMaxCpuCount"

            $commonProps = [System.Collections.Generic.List[string]]@(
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
            if ($useFastDev)
            {
                $commonProps.Add('/p:DubheFastDev=true')
                if ($WithSymbols)
                {
                    $commonProps.Add('/p:DubheFastDevSymbols=true')
                }
            }

            if ($useQuickProjects)
            {
                Write-Host "Building $($quickProjectFiles.Count) project(s) [$modeLabel, quick-no-deps] (jobs=$resolvedMaxCpuCount, priority=$priorityLabel)..." -ForegroundColor Cyan
                foreach ($projFile in $quickProjectFiles)
                {
                    $projArgs = [System.Collections.Generic.List[string]]::new()
                    $projArgs.Add($projFile)
                    $projArgs.Add("/p:SolutionDir=$repoRoot\")
                    $projArgs.Add('/p:BuildProjectReferences=false')
                    foreach ($p in $commonProps) { $projArgs.Add($p) }
                    Invoke-BuildCommand -Executable $msbuild -Arguments $projArgs.ToArray() -UseBelowNormalPriority:$LowImpact
                }
            }
            else
            {
                Write-Host "Building $($targets.Count) target(s) [$modeLabel] (jobs=$resolvedMaxCpuCount, priority=$priorityLabel): $($targets -join ';')" -ForegroundColor Cyan
                $buildArgs = [System.Collections.Generic.List[string]]::new()
                $buildArgs.Add($solution)
                $buildArgs.Add("/t:$($targets -join ';')")
                foreach ($p in $commonProps) { $buildArgs.Add($p) }
                Invoke-BuildCommand -Executable $msbuild -Arguments $buildArgs.ToArray() -UseBelowNormalPriority:$LowImpact
            }
            $swBuild.Stop()
            $buildSeconds = $swBuild.Elapsed.TotalSeconds
        }

        $taef = @(
            (Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_TerminalApp\TE.exe"),
            (Join-Path $repoRoot "bin\$Platform\$outputConfigDir\LocalTests_TerminalApp\TE.exe"),
            (Join-Path $repoRoot "bin\$Platform\$outputConfigDir\UnitTests_SettingsModel\TE.exe"),
            (Get-ChildItem -LiteralPath (Join-Path $repoRoot 'packages') -Recurse -Filter 'TE.exe' -File -ErrorAction SilentlyContinue |
                Where-Object { $_.FullName -match '\\Binaries\\x64\\TE\.exe$' } |
                Select-Object -First 1 -ExpandProperty FullName)
        ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1

        if (-not $taef)
        {
            throw 'TE.exe was not found. Ensure NuGet packages are restored.'
        }

        $headlessToRun = [System.Collections.Generic.List[hashtable]]::new()
        $uiToRun = [System.Collections.Generic.List[hashtable]]::new()
        foreach ($ns in $nativeScopes)
        {
            $meta = $suiteCatalog[$ns]
            if (-not (Test-Path -LiteralPath $meta.TestDll -PathType Leaf))
            {
                throw "Test DLL missing: $($meta.TestDll). Run without -NoBuild."
            }
            $patterns = if (-not [string]::IsNullOrWhiteSpace($Filter)) { @($Filter) } else { $meta.Patterns }
            # WinRT resolves packaged resources relative to the TAEF host. Prefer the
            # suite's own host so a settings-only build never reads another suite's stale PRI.
            $suiteRunner = Join-Path $meta.WorkingDirectory 'TE.exe'
            $suiteObj = @{
                Runner = if (Test-Path -LiteralPath $suiteRunner -PathType Leaf) { $suiteRunner } else { $taef }
                WorkingDirectory = $meta.WorkingDirectory
                TestDll = $meta.TestDll
                Label = $meta.Label
                Patterns = $patterns
            }
            if ($ns -eq 'ui')
            {
                $uiToRun.Add($suiteObj)
            }
            else
            {
                $headlessToRun.Add($suiteObj)
            }
        }

        $swTest = [System.Diagnostics.Stopwatch]::StartNew()
        if ($headlessToRun.Count -gt 0)
        {
        Invoke-TaefSuites -Suites $headlessToRun.ToArray() -RunSerial:$SerialTests
        }
        if ($uiToRun.Count -gt 0)
        {
            Invoke-TaefSuites -Suites $uiToRun.ToArray() -RunSerial
        }
        $swTest.Stop()
        $testSeconds += $swTest.Elapsed.TotalSeconds
    }

    $swTotal.Stop()
    Write-Host ("Fast inner-loop passed! [Build: {0:F1}s | Tests: {1:F1}s | Total: {2:F1}s]" -f $buildSeconds, $testSeconds, $swTotal.Elapsed.TotalSeconds) -ForegroundColor Green
}
finally
{
    if ($null -eq $oldClMpCount)
    {
        Remove-Item Env:\CL_MPCount -ErrorAction SilentlyContinue
    }
    else
    {
        $env:CL_MPCount = $oldClMpCount
    }
    Pop-Location
}

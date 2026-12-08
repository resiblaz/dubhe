[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [switch]$Remove,

    [switch]$IncludeRepoRoot
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))

$exclusionPaths = [System.Collections.Generic.List[string]]::new()
if ($IncludeRepoRoot)
{
    $exclusionPaths.Add($repoRoot)
}
else
{
    foreach ($rel in @(
            'obj',
            'bin',
            'packages',
            'dist',
            'src\cascadia\TerminalApp\Generated Files',
            'src\cascadia\TerminalControl\Generated Files',
            'src\cascadia\TerminalSettingsModel\Generated Files',
            'src\cascadia\TerminalSettingsEditor\Generated Files',
            'src\cascadia\TerminalConnection\Generated Files',
            'src\cascadia\UIHelpers\Generated Files',
            'src\cascadia\UIMarkdown\Generated Files',
            'src\cascadia\CascadiaPackage\bin',
            'src\cascadia\CascadiaPackage\obj'))
    {
        $exclusionPaths.Add((Join-Path $repoRoot $rel))
    }
}

$exclusionProcesses = @(
    'cl.exe',
    'link.exe',
    'lib.exe',
    'mspdbsrv.exe',
    'MSBuild.exe',
    'midlrt.exe',
    'cppwinrt.exe',
    'makepri.exe',
    'TE.exe',
    'TE.ProcessHost.exe'
)

$actionWord = if ($Remove) { 'Remove' } else { 'Add' }
Write-Host "Windows Defender build exclusions ($actionWord):" -ForegroundColor Cyan
Write-Host '  Paths:' -ForegroundColor DarkCyan
foreach ($p in $exclusionPaths)
{
    Write-Host "    - $p"
}
Write-Host '  Processes:' -ForegroundColor DarkCyan
Write-Host "    - $($exclusionProcesses -join ', ')"

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = [Security.Principal.WindowsPrincipal]::new($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin)
{
    $argItems = [System.Collections.Generic.List[string]]@(
        "'-NoLogo'",
        "'-NoProfile'",
        "'-File'",
        "'$PSCommandPath'")
    if ($Remove) { $argItems.Add("'-Remove'") }
    if ($IncludeRepoRoot) { $argItems.Add("'-IncludeRepoRoot'") }
    if ($WhatIfPreference) { $argItems.Add("'-WhatIf'") }
    Write-Host ''
    Write-Host 'Administrator privileges are required to modify Windows Defender preferences.' -ForegroundColor Yellow
    Write-Host 'Run the following command in an elevated PowerShell window:' -ForegroundColor Yellow
    Write-Host "  Start-Process pwsh -Verb RunAs -ArgumentList $($argItems -join ',')" -ForegroundColor White
    return
}

foreach ($p in $exclusionPaths)
{
    if ($PSCmdlet.ShouldProcess($p, "$actionWord Defender ExclusionPath"))
    {
        if ($Remove)
        {
            Remove-MpPreference -ExclusionPath $p -ErrorAction SilentlyContinue
        }
        else
        {
            Add-MpPreference -ExclusionPath $p
        }
    }
}

foreach ($proc in $exclusionProcesses)
{
    if ($PSCmdlet.ShouldProcess($proc, "$actionWord Defender ExclusionProcess"))
    {
        if ($Remove)
        {
            Remove-MpPreference -ExclusionProcess $proc -ErrorAction SilentlyContinue
        }
        else
        {
            Add-MpPreference -ExclusionProcess $proc
        }
    }
}

Write-Host "Defender build exclusions ($actionWord) completed." -ForegroundColor Green

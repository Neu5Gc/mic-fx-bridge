[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $ProjectRoot,
    [Parameter(Mandatory)][string] $ProbeExecutable,
    [Parameter(Mandatory)][string] $StackTracer
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $ProjectRoot).Path
$supervisor = Join-Path $root 'scripts/probe-asio-routing.ps1'
$output = Join-Path $root ('.cache/ASIO-001/synthetic-' + [guid]::NewGuid().ToString('N'))
& $supervisor -Executable $ProbeExecutable -OutputDirectory $output -SimulateHang -TimeoutSeconds 2 -StackTracer $StackTracer
$result = Get-Content -LiteralPath (Join-Path $output 'result.json') -Raw | ConvertFrom-Json
if (-not $result.timedOut -or $result.exitCode -ne -1 -or $result.stackStatus -ne 'captured') {
    throw 'Synthetic stall did not capture native stacks and terminate its owned child.'
}
$stages = [IO.File]::ReadAllText((Join-Path $output 'device-stages.log'))
$stacks = [IO.File]::ReadAllText((Join-Path $output 'native-stacks.log'))
if (-not $stages.Contains('JUCE synthetic logger marker') -or -not $stages.Contains('SIMULATED vendor-call begin')) {
    throw 'Flushed JUCE/phase logging was not retained.'
}
if (-not $stacks.Contains('THREAD ') -or -not $stacks.Contains('MainRoutingUiTests.exe') -or
    -not $stacks.Contains('AsioRouteProbe::run') -or
    $stacks -notmatch 'Captured threads: [1-9][0-9]*') { throw 'Native report lacks the owned executable stack.' }
# Reject even this test's own shell: a PID alone must not authorize attachment.
$rejectedReport = Join-Path $output 'must-not-attach-to-shell.log'
$creation = [Diagnostics.Process]::GetCurrentProcess().StartTime.ToFileTimeUtc()
& $StackTracer ([string]$PID) $ProbeExecutable $rejectedReport ([string]$creation)
if ($LASTEXITCODE -ne 4 -or (Test-Path -LiteralPath $rejectedReport)) { throw 'Stack helper accepted a different executable.' }
# This mode creates no AudioEngine and never enumerates/opens audio devices.
Write-Output 'PASS device-free supervisor: native stacks, JUCE log and owned-child termination.'
exit 0

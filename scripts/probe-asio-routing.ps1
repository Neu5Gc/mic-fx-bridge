[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $Executable,
    [Parameter(Mandatory)][string] $OutputDirectory,
    [string] $InputDriver = '',
    [string] $OutputDevice = '-',
    [ValidateSet('none', 'asio', 'wasapi', 'wasapi-low-latency')][string] $OutputBackend = 'none',
    [ValidateRange(1, 30)][int] $TimeoutSeconds = 20,
    [string] $StackTracer = '',
    [switch] $SameDriverMonitor,
    [switch] $ActivationOnly,
    [switch] $NativeCurrentRate,
    [switch] $SimulateHang
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = (Resolve-Path -LiteralPath $Executable).Path
if ([IO.Path]::GetFileName($exe) -ne 'MainRoutingUiTests.exe') { throw 'Use the opt-in diagnostic test executable.' }
if ($StackTracer) {
    $StackTracer = (Resolve-Path -LiteralPath $StackTracer).Path
    if ([IO.Path]::GetFileName($StackTracer) -ne 'AsioThreadTrace.exe') { throw 'Use the native diagnostic stack helper.' }
}
$output = [IO.Path]::GetFullPath($OutputDirectory)
$prefix = (Join-Path $root '.cache').TrimEnd('\') + '\'
if (-not $output.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $output)) {
    throw 'Use a new cache-owned diagnostic output directory.'
}
if (-not $SimulateHang -and [string]::IsNullOrWhiteSpace($InputDriver)) { throw 'Explicit input ASIO driver required.' }
New-Item -ItemType Directory -Path $output | Out-Null
$trace = Join-Path $output 'device-stages.log'
$arguments = if ($SimulateHang) { @('--asio-probe-simulated-hang', $trace) }
else { @('--asio-route-probe', $InputDriver, $(if ($SameDriverMonitor) { $InputDriver } else { '-' }), $OutputBackend, $OutputDevice, $trace) }
if ($ActivationOnly -or $NativeCurrentRate) {
    if ($SimulateHang -or ($SameDriverMonitor -and -not $NativeCurrentRate) -or $OutputBackend -ne 'none') { throw 'ActivationOnly requires one ASIO driver without audio routes.' }
    $arguments[0] = if ($NativeCurrentRate) { '--asio-current-rate-probe' } else { '--asio-activation-probe' }
}
# Windows CRT argument quoting, without cmd.exe or another shell.
function Quote-Argument([string] $value) {
    '"' + [regex]::Replace([regex]::Replace($value, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"'
}
$start = [Diagnostics.ProcessStartInfo]::new()
$start.FileName = $exe
$start.Arguments = (($arguments | ForEach-Object { Quote-Argument $_ }) -join ' ')
$start.WorkingDirectory = $output
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
$process = [Diagnostics.Process]::new(); $process.StartInfo = $start
if (-not $process.Start()) { throw 'Diagnostic child did not start.' }
$ownedPid = $process.Id
$timedOut = -not $process.WaitForExit($TimeoutSeconds * 1000)
$stackStatus = 'not-requested'
if ($timedOut) {
    try {
        if ($StackTracer -and -not $process.HasExited) {
            $stackStart = [Diagnostics.ProcessStartInfo]::new()
            $stackStart.FileName = $StackTracer
            $stackArguments = @([string]$ownedPid, $exe, (Join-Path $output 'native-stacks.log'), [string]$process.StartTime.ToFileTimeUtc())
            $stackStart.Arguments = (($stackArguments | ForEach-Object { Quote-Argument $_ }) -join ' ')
            $stackStart.UseShellExecute = $false
            $stackStart.CreateNoWindow = $true
            $stackStart.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
            $helper = [Diagnostics.Process]::new(); $helper.StartInfo = $stackStart
            try {
                if (-not $helper.Start()) { throw 'Stack helper did not start.' }
                if (-not $helper.WaitForExit(5000)) {
                    if (-not $helper.HasExited) { $helper.Kill() }
                    $helper.WaitForExit(3000) | Out-Null
                    $stackStatus = 'helper-timeout'
                }
                else { $stackStatus = if ($helper.ExitCode -eq 0) { 'captured' } else { "helper-exit-$($helper.ExitCode)" } }
            }
            finally { $helper.Dispose() }
        }
    }
    catch { $stackStatus = 'capture-error' }
    finally {
        # These objects own the child handles; never enumerate/kill other apps.
        if (-not $process.HasExited) { $process.Kill() }
        if (-not $process.WaitForExit(3000)) { throw "Own diagnostic child $ownedPid did not terminate." }
    }
}
$result = [ordered]@{ pid = $ownedPid; timedOut = $timedOut; exitCode = $process.ExitCode; trace = $trace; stackStatus = $stackStatus }
[IO.File]::WriteAllText((Join-Path $output 'result.json'), ($result | ConvertTo-Json), [Text.UTF8Encoding]::new($false))
if (Test-Path -LiteralPath $trace) { Get-Content -LiteralPath $trace }
$process.Dispose()
if ($SimulateHang) {
    if (-not $timedOut -or -not (Test-Path -LiteralPath $trace) -or
        -not ([IO.File]::ReadAllText($trace)).Contains('SIMULATED vendor-call begin')) { throw 'Supervisor did not preserve and terminate the synthetic hang.' }
    Write-Output 'PASS synthetic hang: last flushed stage retained; only owned child terminated.'
}
elseif ($timedOut) { throw "Diagnostic child timed out; last entered stage is retained in $trace" }
elseif ($result.exitCode -ne 0) { throw "Diagnostic child failed with code $($result.exitCode); inspect $trace" }

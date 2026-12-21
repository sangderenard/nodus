param(
    [string]$Canvas,
    [string]$Library,
    [string]$Map,
    [string]$Bind = '127.0.0.1',
    [int]$Port = 8765,
    [string]$AccessTokenFile,
    [switch]$TransientContractPorts
)

$ErrorActionPreference = 'Stop'
$nodusRoot = Split-Path $PSScriptRoot -Parent
$workspace = Split-Path $nodusRoot -Parent
$gameRoot = Join-Path $workspace 'studio-game'
if (!$Canvas) { $Canvas = Join-Path $gameRoot 'ordered-house/studio-house.canvas' }
if (!$Library) { $Library = Join-Path $gameRoot 'build/Release/nodus_headless.dll' }
$Canvas = (Resolve-Path -LiteralPath $Canvas).Path
$Library = (Resolve-Path -LiteralPath $Library).Path
$canvasDirectory = Split-Path $Canvas -Parent
if (!$Map) {
    $candidate = Join-Path $canvasDirectory 'game/studio-property.sdl.txt'
    if (Test-Path -LiteralPath $candidate -PathType Leaf) { $Map = $candidate }
    elseif ($canvasDirectory -eq (Join-Path $gameRoot 'ordered-house')) {
        $candidate = Join-Path $gameRoot 'house/game/studio-property.sdl.txt'
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { $Map = $candidate }
    }
}
$mapArgs = @()
if ($Map) { $mapArgs = @('--map', (Resolve-Path -LiteralPath $Map).Path) }
$compiler = Join-Path $workspace 'repo-cache/turing-studio-property'
$machineSim = Join-Path $workspace 'repo-cache/power-room-scene-followup/engine_toy'
if (!(Test-Path -LiteralPath $compiler)) { $compiler = Join-Path $workspace 'turing' }
if (!(Test-Path -LiteralPath $machineSim)) { $machineSim = Join-Path $workspace 'engine_toy' }
$settings = @{
    PYTHONPATH = (@($machineSim,$compiler,(Join-Path $workspace 'pcb'),(Join-Path $workspace 'spectral-analyzer'),(Join-Path $workspace 'speaktome')) -join [IO.Path]::PathSeparator)
    NODUS_HEADLESS_LIB = $Library
    NODUS_TENSOR_CORE = Join-Path (Split-Path $Library -Parent) 'nodus_tensor_core.dll'
    NODUS_ROOT = $nodusRoot
    NODUS_EXEC_ROWS = Join-Path $canvasDirectory 'exec-rows.txt'
    NODUS_EXEC_CORE_ROOTS = $canvasDirectory
    NODUS_EXEC_WORK_ROOTS = Join-Path $canvasDirectory 'stills'
    NODUS_STEP_GUARD = '2'
}
if ($TransientContractPorts) { $settings.NODUS_TRANSIENT_CONTRACT_PORTS = '1' }
if ($AccessTokenFile) {
    $token = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $AccessTokenFile).Path).Trim()
    if (!$token) { throw 'The remote access token file is empty' }
    $settings.NODUS_REMOTE_TOKEN = $token
}
$saved = @{}
try {
    foreach ($entry in $settings.GetEnumerator()) {
        $saved[$entry.Key] = [Environment]::GetEnvironmentVariable($entry.Key)
        [Environment]::SetEnvironmentVariable($entry.Key,[string]$entry.Value)
    }
    & (Get-Command python.exe).Source -B (Join-Path $PSScriptRoot 'house_remote.py') $Canvas --library $Library --bind $Bind --port $Port @mapArgs
    if ($LASTEXITCODE) { throw "Remote transport exited with code $LASTEXITCODE" }
} finally {
    foreach ($entry in $saved.GetEnumerator()) {
        [Environment]::SetEnvironmentVariable($entry.Key,$entry.Value)
    }
}

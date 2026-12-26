# Spectral's complex signal solver as Nodus tensor rows: written by Turing, laid as a canvas, run by an instance of its own.
#   -Lay    write the rows and the canvas again first      -Stop   end it      -Always  run whether anybody looks or not
# It serves its own graph page on this machine (http://127.0.0.1:47656/graph) and dials Meowdoku's Nodus, which shows it as the feed
# "Signal graph" once that hosts the link (turing/examples/meowdoku/deploy/instances.json). Whoever hosts it may look at the graph
# and at what its cables carry (--share-samples); nothing can be changed from there.
param([switch]$Lay, [switch]$Stop, [switch]$Always, [int]$Samples = 512, [double]$Rate = 100000)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$bin = "$root\studio-game\build-next\Release"; $home_ = "$root\studio-game\artifacts\signal-graph"
$canvas = "$home_\signal-graph.canvas"; $key = "$root\srv\state\secrets\nodus-links\signal.key"; $pidFile = "$home_\running.pid"
New-Item -ItemType Directory -Force $home_ | Out-Null
if (Test-Path $pidFile) {
    $was = Get-Process -Id (Get-Content $pidFile) -ErrorAction SilentlyContinue
    if ($was -and $was.ProcessName -like 'frontend_shell*') { $was | Stop-Process -Force; $was.WaitForExit(10000) | Out-Null }
    Remove-Item $pidFile
}
if ($Stop) { 'stopped'; return }
if ($Lay -or -not (Test-Path $canvas)) {
    Push-Location "$root\turing"
    try { python -B tools/signal_graph_to_nodus.py --spectral-root "$root\spectral-analyzer" --output-dir $home_ --samples $Samples } finally { Pop-Location }
    if ($LASTEXITCODE) { throw 'the rows were not written' }
    & "$bin\nodus_tensor_program.exe" "$home_\rows" "$home_\signal_graph_check.txt" check 500 2>$null | Select-Object -Last 2
    if ($LASTEXITCODE) { throw 'the rows do not give what the solver gives' }
    & "$bin\nodus_tensor_program.exe" "$home_\rows" "$home_\signal_graph.txt" save $canvas *> $null
    if ($LASTEXITCODE) { throw 'the canvas was not saved' }
}
if (-not (Test-Path $key)) {
    $bytes = [byte[]]::new(32); [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes); [IO.File]::WriteAllBytes($key, $bytes)
}
$arguments = @('--canvas', $canvas, '--offscreen', '--rate', $Rate, '--serve-graph', 47656,
               '--keep-link', "signal:ws:127.0.0.1:47659:signal:$($key.Replace('\','/'))", '--share-samples', 'signal')
# Its three sources rest until somebody has this feed on a page; what follows them has nothing to do then, and goes on where it stopped.
if (-not $Always) { foreach ($t in 'radio_turn', 'voice_turn', 'oscillator_turn') { $arguments += '--rest-unwatched', $t } }
$p = Start-Process "$bin\frontend_shell.exe" -ArgumentList $arguments -WindowStyle Hidden -PassThru -WorkingDirectory $home_ `
     -RedirectStandardOutput "$home_\out.log" -RedirectStandardError "$home_\err.log"
[IO.File]::WriteAllText($pidFile, [string]$p.Id)
"running as $($p.Id): http://127.0.0.1:47656/graph"

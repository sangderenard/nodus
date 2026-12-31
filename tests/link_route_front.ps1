# link_route_front.ps1: the front route map through a real Apache, without touching a live front. It starts a private
# Apache on 127.0.0.1:<Port> whose only rule is the production link rule with the route map (RewriteMap txt:), runs
# link_route_test with that map and port (two links, each dialed by its own name through the front), and stops Apache.
#
#   .\tests\link_route_front.ps1 -Build .\build-win\Release [-Httpd C:\Apache24\bin\httpd.exe] [-Port 47690]
#   .\tests\link_route_front.ps1 -RoutesOnly   # check routing without the native build
param(
    [Parameter(Mandatory = $true, ParameterSetName = 'Native')][string]$Build,
    [Parameter(Mandatory = $true, ParameterSetName = 'Routes')][switch]$RoutesOnly,
    [string]$Httpd = 'C:\Apache24\bin\httpd.exe',
    [int]$Port = 47690
)
$ErrorActionPreference = 'Stop'
$work = Join-Path $env:TEMP ("link_route_front_" + [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds())
New-Item -ItemType Directory -Force $work | Out-Null
$root = Split-Path -Parent (Split-Path -Parent $Httpd)
$map = (Join-Path $work 'link.map') -replace '\\', '/'
$conf = Join-Path $work 'front.conf'
function Test-LinkRoute($Name, $Channel, $Expected) {
    $path = "/ws/link/$Name/$Channel"
    $client = [Net.Sockets.TcpClient]::new('127.0.0.1', $Port)
    try {
        $stream = $client.GetStream()
        $stream.ReadTimeout = 5000
        $request = "GET $path HTTP/1.1`r`nHost: 127.0.0.1`r`nConnection: Upgrade`r`nUpgrade: websocket`r`n`r`n"
        $bytes = [Text.Encoding]::ASCII.GetBytes($request)
        $stream.Write($bytes, 0, $bytes.Length)
        $reader = [IO.StreamReader]::new($stream)
        $status = $reader.ReadLineAsync()
        $deadline = [DateTime]::UtcNow.AddSeconds(5)
        while (!$status.IsCompleted -and !$mapped.Pending() -and !$fallback.Pending()) {
            if ([DateTime]::UtcNow -gt $deadline) { throw "Timeout on $path" }
            Start-Sleep -Milliseconds 10
        }
        if ($null -eq $Expected) {
            if (!$status.IsCompleted -or $status.Result -notmatch '^HTTP/1\.[01] 503 ' -or $mapped.Pending() -or $fallback.Pending()) {
                throw "Expected 503 with no listener contact for $path"
            }
        } else {
            if (!$Expected.Pending()) { throw "Wrong or missing listener for $path" }
            $peer = $Expected.AcceptTcpClient()
            try {
                $peer.ReceiveTimeout = 5000
                $line = [IO.StreamReader]::new($peer.GetStream()).ReadLine()
                if (!$line.StartsWith("GET $path ") -or $mapped.Pending() -or $fallback.Pending()) {
                    throw "Unexpected proxy request for $path ($line)"
                }
            } finally { $peer.Dispose() }
        }
        Write-Host "OK $path"
    } finally { $client.Dispose() }
}

# Keep the Windows [LINK] block in sync with Turing's meowdoku-proxy.conf.
$rules = @'
    <IfDefine MEOWDOKU_LINK_ROUTES>
        RewriteMap linkroutes "txt:${MEOWDOKU_LINK_ROUTES}"
        # Capture a map hit once. A nested Define in a RewriteMap default can become a literal hostname.
        RewriteCond %{HTTP:Upgrade} =websocket [NC]
        RewriteCond ${linkroutes:$1} ^(.+)$
        RewriteRule ^/ws/link/([A-Za-z0-9._-]+)/(control|bulk)$ ws://%1/ws/link/$1/$2 [P,L]
        # Only misses reach here. Refuse player pairs before the ordinary default below.
        RewriteCond %{HTTP:Upgrade} =websocket [NC]
        RewriteRule ^/ws/link/(play-[0-9a-f]{32}-[0-9]+)/(control|bulk)$ - [R=503,L]
    </IfDefine>
    RewriteCond %{HTTP:Upgrade} =websocket [NC]
    RewriteRule ^/ws/link/([A-Za-z0-9._-]+)/(control|bulk)$ ws://${MEOWDOKU_LINK_UPSTREAM}/ws/link/$1/$2 [P,L]
'@
$mapped = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$fallback = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$apache = $null
try {
    $mapped.Start()
    $fallback.Start()
    $player = 'play-' + ('a' * 32)
    $target = "127.0.0.1:$($mapped.LocalEndpoint.Port)"
    Set-Content -Path $map -Value @("ordinary $target", "$player-1 $target") -Encoding ascii
@"
ServerRoot "$($root -replace '\\', '/')"
Listen 127.0.0.1:$Port
ServerName 127.0.0.1
LoadModule authz_core_module modules/mod_authz_core.so
LoadModule rewrite_module modules/mod_rewrite.so
LoadModule proxy_module modules/mod_proxy.so
LoadModule proxy_http_module modules/mod_proxy_http.so
LoadModule proxy_wstunnel_module modules/mod_proxy_wstunnel.so
PidFile "$($work -replace '\\', '/')/httpd.pid"
ErrorLog "$($work -replace '\\', '/')/error.log"
LogLevel warn rewrite:trace2
Define MEOWDOKU_LINK_UPSTREAM "127.0.0.1:$($fallback.LocalEndpoint.Port)"
Define MEOWDOKU_LINK_ROUTES "$map"
RewriteEngine On
$rules
RewriteRule ^ - [R=404,L]
"@ | Set-Content -Path $conf -Encoding ascii

    & $Httpd -t -f $conf
    if ($LASTEXITCODE) { throw "the private front's configuration is refused" }
    # Single-process mode keeps the private test independent of Windows service plumbing.
    $apache = Start-Process $Httpd -ArgumentList @('-X', '-f', ('"{0}"' -f $conf)) -PassThru -WindowStyle Hidden
    $until = (Get-Date).AddSeconds(20)
    while ($true) {
        if ($apache.HasExited) { throw "Private Apache exited during startup. See $work\error.log" }
        $probe = [Net.Sockets.TcpClient]::new()
        try { $probe.Connect('127.0.0.1', $Port); break }
        catch [Net.Sockets.SocketException] {
            if ((Get-Date) -ge $until) { throw }
            Start-Sleep -Milliseconds 100
        } finally { $probe.Dispose() }
    }
    foreach ($channel in 'control', 'bulk') {
        Test-LinkRoute 'ordinary' $channel $mapped
        Test-LinkRoute "$player-1" $channel $mapped
        Test-LinkRoute 'unmapped' $channel $fallback
        Test-LinkRoute "$player-2" $channel $null
    }
    if ($RoutesOnly) { return }
    Set-Content -Path $map -Value '# routes' -Encoding ascii
    $env:Path = "$Build;$env:Path"
    & (Join-Path $Build 'link_route_test.exe') $work $map $Port 2>&1 |
        Where-Object { $_ -match '^(hosts|map|through|FAIL|FAILED|OK|#|mesh|someone)' }
    $code = $LASTEXITCODE
} finally {
    $mapped.Stop()
    $fallback.Stop()
    if ($apache -and !$apache.HasExited) {
        Stop-Process -InputObject $apache -Force
        $apache.WaitForExit()
    }
}
Write-Host "front log: $work\error.log"
exit $code

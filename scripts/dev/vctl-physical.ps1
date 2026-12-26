<#
.SYNOPSIS
    One-command launcher for the IT4062 physical BLE vehicle demonstration.
.DESCRIPTION
    Compatible with Windows PowerShell 5.1.
    1. Resolves repository root and validates local files & Python/Bleak dependencies.
    2. Loads or initializes non-secret local config (%LOCALAPPDATA%\IT4062\vctl-physical-config.json).
    3. Acquires an exclusive instance lock and verifies Bridge port availability.
    4. Validates SSH connectivity, remote repo revision, and VM supervisor prerequisites.
    5. Starts bridge/vctl_ble_bridge.py in background and waits for TCP listener readiness.
    6. Opens interactive SSH TTY running scripts/dev/vctl-physical.sh (Controller TUI).
    7. Cleans up only the processes owned by this invocation.
#>
[CmdletBinding()]
param(
    [switch]$Mock,
    [switch]$Diagnose,
    [switch]$Configure,
    [switch]$SkipRevisionCheck,
    [string]$ConfigPath = '',
    [string]$BleAddress = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Write-Info {
    param([string]$Message)
    Write-Host "[vctl-physical] $Message"
}

function Write-WarnLine {
    param([string]$Message)
    Write-Host "[vctl-physical] WARNING: $Message" -ForegroundColor Yellow
}

function Invoke-NativeCaptured {
    param(
        [string]$Exe,
        [string[]]$ArgList
    )
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $raw = & $Exe @ArgList 2>&1
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    $lines = @()
    if ($null -ne $raw) {
        foreach ($item in $raw) {
            if ($null -ne $item) { $lines += $item.ToString() }
        }
    }
    return [PSCustomObject]@{
        ExitCode = $code
        Lines = $lines
    }
}

function Format-ProcessArg {
    param([string]$Value)
    if ($Value -match '[\s"]') {
        return '"' + $Value.Replace('"', '\"') + '"'
    }
    return $Value
}

function Test-PrivateIPv4 {
    param([string]$Value)
    if ([string]::IsNullOrWhiteSpace($Value)) { return $false }
    $addr = $null
    if (-not [System.Net.IPAddress]::TryParse($Value.Trim(), [ref]$addr)) { return $false }
    if ($addr.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) { return $false }
    $bytes = $addr.GetAddressBytes()
    if ($bytes[0] -eq 127) { return $true }
    if ($bytes[0] -eq 10) { return $true }
    if ($bytes[0] -eq 172 -and $bytes[1] -ge 16 -and $bytes[1] -le 31) { return $true }
    if ($bytes[0] -eq 192 -and $bytes[1] -eq 168) { return $true }
    return $false
}

function Resolve-PythonExe {
    param([string]$Configured, [string]$RepoRoot)
    $candidates = @()
    if (-not [string]::IsNullOrWhiteSpace($Configured)) { $candidates += $Configured }
    $venvPy = Join-Path $RepoRoot '.venv\Scripts\python.exe'
    if (Test-Path -LiteralPath $venvPy) { $candidates += $venvPy }
    $pyCmd = Get-Command 'py' -ErrorAction SilentlyContinue
    if ($null -ne $pyCmd) { $candidates += 'py' }
    $pythonCmd = Get-Command 'python' -ErrorAction SilentlyContinue
    if ($null -ne $pythonCmd) { $candidates += $pythonCmd.Source }

    foreach ($cand in $candidates) {
        try {
            if ($cand -eq 'py') {
                $ver = & py -3 -c "import sys; print('%d.%d' % sys.version_info[:2]); print(sys.executable)" 2>$null
            } else {
                $ver = & $cand -c "import sys; print('%d.%d' % sys.version_info[:2]); print(sys.executable)" 2>$null
            }
            if ($LASTEXITCODE -eq 0 -and $null -ne $ver -and $ver.Count -ge 2) {
                $parts = $ver[0].Trim().Split('.')
                if ([int]$parts[0] -ge 3 -and [int]$parts[1] -ge 11) {
                    return $ver[1].Trim()
                }
            }
        } catch {
        }
    }
    throw "Python 3.11+ not found. Install Python 3.11+ or create .venv and run: py -3 -m venv .venv; .\.venv\Scripts\python.exe -m pip install 'bleak>=1.0,<4'"
}

function Get-PrivateIPv4Candidates {
    $results = @()
    try {
        $ips = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction Stop | Where-Object {
            $_.IPAddress -ne '127.0.0.1' -and (Test-PrivateIPv4 $_.IPAddress)
        }
        foreach ($ip in $ips) {
            $results += [PSCustomObject]@{
                IPAddress = $ip.IPAddress
                InterfaceAlias = $ip.InterfaceAlias
            }
        }
    } catch {
    }
    return $results
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$BridgeScript = Join-Path $RepoRoot 'bridge\vctl_ble_bridge.py'
$BleCarScript = Join-Path $RepoRoot 'bridge\ble_car.py'
$CalToolScript = Join-Path $RepoRoot 'bridge\motor_calibration.py'
$CanonicalCalPath = Join-Path $RepoRoot 'firmware\ESP32_BLE_Car\motor_calibration.h'
$VmScriptRel = 'scripts/dev/vctl-physical.sh'
$VmScriptLocal = Join-Path $RepoRoot 'scripts\dev\vctl-physical.sh'

foreach ($required in @($BridgeScript, $BleCarScript, $CalToolScript, $CanonicalCalPath, $VmScriptLocal)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Missing required repository file: $required"
    }
}

$sshCmd = Get-Command 'ssh' -ErrorAction SilentlyContinue
if ($null -eq $sshCmd) {
    throw "OpenSSH client (ssh.exe) not found on PATH. Enable Windows OpenSSH Client."
}

$StateDir = Join-Path $env:LOCALAPPDATA 'IT4062'
if (-not (Test-Path -LiteralPath $StateDir)) {
    New-Item -ItemType Directory -Path $StateDir -Force | Out-Null
}
if ([string]::IsNullOrWhiteSpace($ConfigPath)) {
    $ConfigPath = Join-Path $StateDir 'vctl-physical-config.json'
}

$cfg = [ordered]@{
    sshHost = 'minh@networklab'
    remoteRepo = '/home/minh/IT4062/project'
    serverPort = 9001
    bridgePort = 9500
    bleDevice = 'IT4062-CAR'
    windowsBridgeIp = ''
    vmPrivateIp = ''
    pythonExe = ''
    scanTimeoutSec = 10
}

if (Test-Path -LiteralPath $ConfigPath -PathType Leaf) {
    $loaded = Get-Content -LiteralPath $ConfigPath -Raw | ConvertFrom-Json
    foreach ($k in @('sshHost', 'remoteRepo', 'serverPort', 'bridgePort', 'bleDevice', 'windowsBridgeIp', 'vmPrivateIp', 'pythonExe', 'scanTimeoutSec')) {
        if ($null -ne $loaded.PSObject.Properties[$k] -and $null -ne $loaded.$k -and "$($loaded.$k)" -ne '') {
            $cfg[$k] = $loaded.$k
        }
    }
}

$needsSave = $Configure -or (-not (Test-Path -LiteralPath $ConfigPath -PathType Leaf))
if ($Configure -or (-not (Test-PrivateIPv4 $cfg.windowsBridgeIp))) {
    $candidates = @(Get-PrivateIPv4Candidates)
    if ($candidates.Count -gt 0) {
        Write-Info "Detected Windows private IPv4 interfaces:"
        for ($i = 0; $i -lt $candidates.Count; $i++) {
            Write-Host ("  [{0}] {1} ({2})" -f ($i + 1), $candidates[$i].IPAddress, $candidates[$i].InterfaceAlias)
        }
    }
    if (-not (Test-PrivateIPv4 $cfg.windowsBridgeIp) -or $Configure) {
        $defaultIp = if (Test-PrivateIPv4 $cfg.windowsBridgeIp) { $cfg.windowsBridgeIp } elseif ($candidates.Count -eq 1) { $candidates[0].IPAddress } else { '' }
        $prompt = if ($defaultIp) { "Windows VM-facing private IPv4 [$defaultIp]" } else { "Windows VM-facing private IPv4 (e.g. 192.168.250.1)" }
        $entered = (Read-Host $prompt).Trim()
        if ($entered -eq '' -and $defaultIp -ne '') { $entered = $defaultIp }
        if (-not (Test-PrivateIPv4 $entered)) {
            throw "Invalid private IPv4 address: '$entered'. Wildcard or public addresses are refused."
        }
        $cfg.windowsBridgeIp = $entered
        $needsSave = $true
    }
}

if ($Configure) {
    $sshIn = (Read-Host "VM SSH host [$($cfg.sshHost)]").Trim()
    if ($sshIn -ne '') { $cfg.sshHost = $sshIn }
    $repoIn = (Read-Host "VM repository path [$($cfg.remoteRepo)]").Trim()
    if ($repoIn -ne '') { $cfg.remoteRepo = $repoIn }
    $srvIn = (Read-Host "VM server port [$($cfg.serverPort)]").Trim()
    if ($srvIn -ne '') { $cfg.serverPort = [int]$srvIn }
    $brIn = (Read-Host "Windows Bridge port [$($cfg.bridgePort)]").Trim()
    if ($brIn -ne '') { $cfg.bridgePort = [int]$brIn }
    $vmIpIn = (Read-Host "VM private IPv4 for firewall note (optional) [$($cfg.vmPrivateIp)]").Trim()
    if ($vmIpIn -ne '') { $cfg.vmPrivateIp = $vmIpIn }
    $needsSave = $true
}

if ($needsSave) {
    $cfg | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $ConfigPath -Encoding UTF8
    Write-Info "Saved local settings to $ConfigPath"
    Write-Info "Optional first-time Administrator firewall rule (narrowly scoped to VM):"
    $vmAddrNote = if ($cfg.vmPrivateIp) { $cfg.vmPrivateIp } else { '<VM-PRIVATE-IP>' }
    Write-Host "  New-NetFirewallRule -Name 'IT4062PhysicalDemo-Tcp$($cfg.bridgePort)' -DisplayName 'IT4062 BLE Bridge (VM only)' -Direction Inbound -Protocol TCP -LocalPort $($cfg.bridgePort) -LocalAddress $($cfg.windowsBridgeIp) -RemoteAddress $vmAddrNote -Profile Private -Action Allow"
}

$PythonExe = Resolve-PythonExe -Configured $cfg.pythonExe -RepoRoot $RepoRoot
if ($cfg.pythonExe -ne $PythonExe) {
    $cfg.pythonExe = $PythonExe
    $cfg | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $ConfigPath -Encoding UTF8
}

if (-not $Mock) {
    & $PythonExe -c "import bleak" 2>$null
    if ($LASTEXITCODE -ne 0) {
        throw "Python package 'bleak' is missing in $PythonExe. Install with: `"$PythonExe`" -m pip install 'bleak>=1.0,<4'"
    }
}

$calCheck = Invoke-NativeCaptured -Exe $PythonExe -ArgList @($CalToolScript, '--check', $CanonicalCalPath)
if ($calCheck.ExitCode -ne 0) {
    $calErr = ($calCheck.Lines -join "`n").Trim()
    throw "Invalid canonical motor calibration ($CanonicalCalPath): $calErr"
}

$LockPath = Join-Path $StateDir 'vctl-physical.lock'
$LockStream = $null
try {
    $LockStream = [System.IO.File]::Open($LockPath, [System.IO.FileMode]::OpenOrCreate, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
} catch {
    throw "Another vctl-physical.ps1 instance is already running (lock: $LockPath)."
}

$BridgeProc = $null
$WinCalPort = 0
$CalToken = ''
$PrevCalTokenEnv = $env:VCTL_CAL_TOKEN
$Timestamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$LogDir = Join-Path $StateDir ("logs\" + $Timestamp)
New-Item -ItemType Directory -Path $LogDir -Force | Out-Null
$BridgeOutLog = Join-Path $LogDir 'bridge.stdout.log'
$BridgeErrLog = Join-Path $LogDir 'bridge.stderr.log'
$StopConfirmedClean = $false

try {
    # Verify Bridge port is free and bindable on the configured private IPv4 before SSH/launch.
    $probeListener = $null
    try {
        $probeAddr = [System.Net.IPAddress]::Parse($cfg.windowsBridgeIp)
        $probeListener = New-Object System.Net.Sockets.TcpListener($probeAddr, [int]$cfg.bridgePort)
        $probeListener.Start()
        $probeListener.Stop()
    } catch {
        throw "Windows Bridge port $($cfg.windowsBridgeIp):$($cfg.bridgePort) is occupied or cannot bind: $($_.Exception.Message)"
    } finally {
        if ($null -ne $probeListener) {
            try { $probeListener.Stop() } catch {}
        }
    }

    # SSH connectivity + remote repository revision + VM supervisor preflight.
    $localHead = ''
    $gitCmd = Get-Command 'git' -ErrorAction SilentlyContinue
    if ($null -ne $gitCmd) {
        $gitRes = Invoke-NativeCaptured -Exe 'git' -ArgList @('-C', $RepoRoot, 'rev-parse', 'HEAD')
        if ($gitRes.ExitCode -eq 0 -and $gitRes.Lines.Count -gt 0) {
            $localHead = $gitRes.Lines[0].Trim()
        }
    }
    $remoteRepoEsc = $cfg.remoteRepo.Replace("'", "'\''")
    $remoteCheckCmd = "cd '$remoteRepoEsc' && git rev-parse HEAD && bash $VmScriptRel --bridge-host $($cfg.windowsBridgeIp) --bridge-port $($cfg.bridgePort) --server-port $($cfg.serverPort) --check-only"
    Write-Info "Checking SSH connectivity and VM readiness ($($cfg.sshHost))..."
    $sshRes = Invoke-NativeCaptured -Exe 'ssh' -ArgList @('-o', 'BatchMode=yes', '-o', 'ConnectTimeout=8', $cfg.sshHost, $remoteCheckCmd)
    if ($sshRes.ExitCode -ne 0) {
        $joined = ($sshRes.Lines -join "`n").Trim()
        if ($joined -match 'Permission denied|Authentication failed|Host key verification') {
            throw "SSH authentication failed for $($cfg.sshHost). Configure SSH key access (do not commit credentials). Details: $joined"
        }
        throw "SSH/VM preflight failed for $($cfg.sshHost): $joined"
    }
    $remoteHead = if ($sshRes.Lines.Count -gt 0) { $sshRes.Lines[0].Trim() } else { '' }
    $vmCalPort = 0
    foreach ($line in $sshRes.Lines) {
        if ($line -match 'free_cal_port=(\d+)') {
            $vmCalPort = [int]$Matches[1]
        }
    }
    if (-not $SkipRevisionCheck -and $localHead -ne '' -and $remoteHead -ne $localHead) {
        throw "Repository revision mismatch: Windows HEAD=$localHead vs VM HEAD=$remoteHead. Pull the same commit on both machines (or pass -SkipRevisionCheck)."
    }

    if ($Diagnose) {
        Write-Info "Preflight OK (Windows/VM HEAD=$remoteHead, Bridge port=$($cfg.windowsBridgeIp):$($cfg.bridgePort))."
        if (-not $Mock) {
            Write-Info "Scanning BLE for '$($cfg.bleDevice)' ($($cfg.scanTimeoutSec)s)..."
            $scanCode = "import asyncio, sys; from bleak import BleakScanner; devs = asyncio.run(BleakScanner.discover(timeout=float(sys.argv[1]))); names = sorted({d.name for d in devs if d.name}); print('FOUND:' + ','.join(names)); sys.exit(0 if sys.argv[2] in names else (3 if 'IT4062-BENCH' in names else 2))"
            $scanRes = Invoke-NativeCaptured -Exe $PythonExe -ArgList @('-c', $scanCode, "$($cfg.scanTimeoutSec)", $cfg.bleDevice)
            $scanOutText = ($scanRes.Lines -join "`n").Trim()
            if ($scanOutText) { Write-Info $scanOutText }
            if ($scanRes.ExitCode -eq 3) {
                throw "ESP32 is advertising IT4062-BENCH instead of IT4062-CAR. Flash production BLE firmware (IT4062_USB=0, IT4062_BENCH=0)."
            } elseif ($scanRes.ExitCode -eq 2) {
                throw "BLE device '$($cfg.bleDevice)' not found. Ensure ESP32 is powered independently and in range."
            } elseif ($scanRes.ExitCode -ne 0) {
                throw "Bluetooth scan failed (adapter unavailable or Bleak error)."
            }
            Write-Info "BLE device '$($cfg.bleDevice)' is advertising."
        } else {
            Write-Info "*** MOCK MODE diagnostics complete (Bluetooth scan skipped) ***"
        }
        return
    }

    if ($Mock) {
        Write-Host "============================================================" -ForegroundColor Yellow
        Write-Host "  *** MOCK MODE: no Bluetooth, no vehicle will move ***" -ForegroundColor Yellow
        Write-Host "============================================================" -ForegroundColor Yellow
    }

    $rng = New-Object System.Security.Cryptography.RNGCryptoServiceProvider
    $tokenBytes = New-Object byte[] 32
    $rng.GetBytes($tokenBytes)
    $rng.Dispose()
    $CalToken = ([System.BitConverter]::ToString($tokenBytes)).Replace('-', '').ToLowerInvariant()
    $env:VCTL_CAL_TOKEN = $CalToken

    $bridgeArgs = @(
        '-u', (Format-ProcessArg $BridgeScript),
        '--listen-host', $cfg.windowsBridgeIp,
        '--listen-port', "$($cfg.bridgePort)",
        '--cal-listen-port', '0',
        '--log-level', 'DEBUG'
    )
    if ($Mock) {
        $mockCalFile = Join-Path $LogDir 'motor_calibration.mock.h'
        Copy-Item -LiteralPath $CanonicalCalPath -Destination $mockCalFile -Force
        $bridgeArgs += @('--mock', '--calibration-file', (Format-ProcessArg $mockCalFile), '--no-cal-sync')
    } else {
        $bridgeArgs += @(
            '--calibration-file', (Format-ProcessArg $CanonicalCalPath),
            '--cal-sync-repo', (Format-ProcessArg $RepoRoot),
            '--cal-sync-ssh-host', (Format-ProcessArg $cfg.sshHost),
            '--cal-sync-remote-repo', (Format-ProcessArg $cfg.remoteRepo),
            '--ble-name', (Format-ProcessArg $cfg.bleDevice),
            '--scan-timeout', "$($cfg.scanTimeoutSec)"
        )
        if (-not [string]::IsNullOrWhiteSpace($BleAddress)) {
            $bridgeArgs += @('--ble-address', $BleAddress)
        }
    }

    Write-Info "Starting Windows Bridge on $($cfg.windowsBridgeIp):$($cfg.bridgePort)..."
    $BridgeProc = Start-Process -FilePath $PythonExe -ArgumentList $bridgeArgs -WorkingDirectory $RepoRoot `
        -NoNewWindow -PassThru -RedirectStandardOutput $BridgeOutLog -RedirectStandardError $BridgeErrLog

    # Wait for Bridge listener banner without connecting to its single-client TCP port.
    $listenMarker = "listening on $($cfg.windowsBridgeIp):$($cfg.bridgePort)"
    $readyDeadline = (Get-Date).AddSeconds(10)
    $bridgeListening = $false
    while ((Get-Date) -lt $readyDeadline) {
        if ($BridgeProc.HasExited) {
            $errText = if (Test-Path $BridgeErrLog) { Get-Content -LiteralPath $BridgeErrLog -Raw } else { '' }
            throw "Windows Bridge exited early (code $($BridgeProc.ExitCode)). $errText"
        }
        if (Test-Path -LiteralPath $BridgeOutLog) {
            $outText = Get-Content -LiteralPath $BridgeOutLog -Raw -ErrorAction SilentlyContinue
            if ($outText -and $outText -match 'calibration listening on 127\.0\.0\.1:(\d+)') {
                $WinCalPort = [int]$Matches[1]
            }
            if ($outText -and $outText.Contains($listenMarker) -and $WinCalPort -gt 0) {
                $bridgeListening = $true
                break
            }
        }
        Start-Sleep -Milliseconds 100
    }
    if (-not $bridgeListening) {
        throw "Timed out waiting for Windows Bridge listener ($listenMarker). Check logs in $LogDir"
    }
    if (-not $Mock) {
        Write-Info "Bridge TCP listener up. ESP32 BLE connection starts when VM Vehicle Agent connects."
    }

    $calFlag = ''
    $sshForwardArgs = @()
    if ($vmCalPort -gt 0 -and $WinCalPort -gt 0) {
        $remoteTokenPath = "`${XDG_RUNTIME_DIR:-`$HOME/.local/state}/vctl-physical-demo/cal.token"
        $stageRes = $CalToken | & ssh -o BatchMode=yes -o ConnectTimeout=8 $cfg.sshHost "umask 077 && mkdir -p `$(dirname `"$remoteTokenPath`") && cat > `"$remoteTokenPath`" && chmod 600 `"$remoteTokenPath`" && printf '%s' `"$remoteTokenPath`""
        if ($LASTEXITCODE -eq 0 -and $stageRes) {
            $stagedPath = ($stageRes | Select-Object -Last 1).ToString().Trim()
            $calFlag = " --cal-port $vmCalPort --cal-token-file '$($stagedPath.Replace("'", "'\''"))'"
            $sshForwardArgs = @('-o', 'ExitOnForwardFailure=yes', '-R', "127.0.0.1:${vmCalPort}:127.0.0.1:${WinCalPort}")
        }
    }

    $mockFlag = if ($Mock) { ' --mock' } else { '' }
    $vmCmd = "cd '$remoteRepoEsc' && bash $VmScriptRel --bridge-host $($cfg.windowsBridgeIp) --bridge-port $($cfg.bridgePort) --server-port $($cfg.serverPort)$mockFlag$calFlag"
    Write-Info "Launching Controller TUI over SSH..."
    & ssh -tt -o ServerAliveInterval=5 -o ServerAliveCountMax=3 @sshForwardArgs $cfg.sshHost $vmCmd
    $sshExit = $LASTEXITCODE
    if ($sshExit -eq 0) {
        $StopConfirmedClean = $true
    } else {
        Write-WarnLine "SSH/TUI session ended with exit code $sshExit."
    }
} finally {
    $env:VCTL_CAL_TOKEN = $PrevCalTokenEnv
    if ($null -ne $BridgeProc) {
        if (-not $BridgeProc.HasExited -and $WinCalPort -gt 0) {
            try {
                $syncTcp = New-Object System.Net.Sockets.TcpClient
                $syncTcp.Connect('127.0.0.1', $WinCalPort)
                $syncStream = $syncTcp.GetStream()
                $syncStream.ReadTimeout = 12000
                $syncWriter = New-Object System.IO.StreamWriter($syncStream)
                $syncWriter.AutoFlush = $true
                $syncReader = New-Object System.IO.StreamReader($syncStream)
                if ($CalToken -ne '') {
                    $syncWriter.WriteLine("{`"type`":`"auth`",`"token`":`"$CalToken`"}")
                    [void]$syncReader.ReadLine()
                }
                $syncWriter.WriteLine("{`"type`":`"shutdown_sync`"}")
                [void]$syncReader.ReadLine()
                $syncTcp.Close()
            } catch {
            }
        }
        # Allow bounded time for Bridge teardown STOP + final Git/VM sync after Agent/SSH disconnects.
        $waitEnd = (Get-Date).AddSeconds(12)
        while (-not $BridgeProc.HasExited -and (Get-Date) -lt $waitEnd) {
            Start-Sleep -Milliseconds 100
        }
        if (-not $BridgeProc.HasExited) {
            try {
                Stop-Process -Id $BridgeProc.Id -Force -ErrorAction SilentlyContinue
            } catch {
            }
        }
    }
    if (Test-Path -LiteralPath $BridgeErrLog) {
        $diag = Get-Content -LiteralPath $BridgeErrLog -Raw -ErrorAction SilentlyContinue
        if ($diag -match 'IT4062-BENCH') {
            Write-WarnLine "Detected IT4062-BENCH advertising instead of IT4062-CAR. Reflash production BLE firmware."
        } elseif ($diag -match 'not found') {
            Write-WarnLine "ESP32 BLE device '$($cfg.bleDevice)' was not found. Check vehicle power and range."
        } elseif ($diag -match 'Bluetooth|adapter') {
            Write-WarnLine "Bluetooth adapter or Bleak error detected in Bridge log."
        }
        if ($diag -match 'teardown STOP not confirmed|device fault|link lost') {
            $StopConfirmedClean = $false
        }
    }
    if (-not $StopConfirmedClean -and -not $Diagnose) {
        Write-WarnLine "Session did not end cleanly. If motor output state is uncertain, cut motor power immediately."
    }
    Write-Info "Diagnostic logs: $LogDir"
    if ($null -ne $LockStream) {
        $LockStream.Dispose()
    }
}

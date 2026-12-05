# Tells Oxide Operations (Fork/ops) how a ship to stable goes: ship.ps1 dot-sources this, starts a report once it knows
# what it ships, reports each step, and completes the report at the end or when it fails.
#
# It does nothing unless Fork/ops/setup.ps1 has stored, in %USERPROFILE%\.oxide\publish\, the dashboard's address
# (ops-url.txt) and the ingest token (ops-ingest.dpapi, encrypted with DPAPI for this Windows user). Each event gets
# five seconds; one that fails is dropped, and never stops a ship.

$script:OxideShip = $null

function Get-OxideOpsSettings {
    $folder = Join-Path $env:USERPROFILE '.oxide\publish'
    $urlFile = Join-Path $folder 'ops-url.txt'
    $tokenFile = Join-Path $folder 'ops-ingest.dpapi'
    if (-not (Test-Path $urlFile) -or -not (Test-Path $tokenFile)) { return $null }
    try {
        Add-Type -AssemblyName System.Security
        $protected = [Convert]::FromBase64String((Get-Content $tokenFile -Raw).Trim())
        $bytes = [Security.Cryptography.ProtectedData]::Unprotect($protected, $null, [Security.Cryptography.DataProtectionScope]::CurrentUser)
        return @{ Url = (Get-Content $urlFile -Raw).Trim().TrimEnd('/'); Token = [Text.Encoding]::UTF8.GetString($bytes) }
    } catch {
        Write-Verbose "Oxide Operations is not reported to: $($_.Exception.Message)"
        return $null
    }
}

function Get-OxideOpsTime { (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ') }

function Send-OxideShipEvent([hashtable] $Fields) {
    if (-not $script:OxideShip) { return }
    $Fields.ship = $script:OxideShip.Id
    try {
        Invoke-RestMethod -Method Post -Uri "$($script:OxideShip.Url)/ingest/ship" -UseBasicParsing -TimeoutSec 5 `
            -Headers @{ Authorization = "Bearer $($script:OxideShip.Token)" } -ContentType 'application/json' `
            -Body ([Text.Encoding]::UTF8.GetBytes(($Fields | ConvertTo-Json -Depth 5 -Compress))) | Out-Null
    } catch {
        Write-Verbose "Oxide Operations did not take the ship's event: $($_.Exception.Message)"
    }
}

function Start-OxideShipReport([string] $Commit, [string] $Branch, [bool] $Dirty, [string[]] $Notes) {
    $settings = Get-OxideOpsSettings
    if (-not $settings) { return }
    $id = '{0}-{1}' -f (Get-Date).ToUniversalTime().ToString('yyyyMMdd-HHmmss'), [guid]::NewGuid().ToString('N').Substring(0, 6)
    $script:OxideShip = @{ Id = $id; Url = $settings.Url; Token = $settings.Token; Step = $null }
    Send-OxideShipEvent @{ type = 'start'; startedAt = (Get-OxideOpsTime); commit = $Commit; branch = $Branch; dirty = $Dirty; notes = @($Notes | Select-Object -First 20) }
}

# Ends the step that is going, as passed, and starts the next one.
function Write-OxideShipStep([string] $Name) {
    if (-not $script:OxideShip) { return }
    $now = Get-OxideOpsTime
    if ($script:OxideShip.Step) {
        Send-OxideShipEvent @{ type = 'step'; step = @{ name = $script:OxideShip.Step; status = 'completed'; conclusion = 'success'; completedAt = $now } }
    }
    $script:OxideShip.Step = $Name
    Send-OxideShipEvent @{ type = 'step'; step = @{ name = $Name; status = 'in_progress'; startedAt = $now } }
}

function Complete-OxideShipReport([string] $Conclusion, [string] $ReleaseId = '', [string] $Where = '', [string] $Message = '') {
    if (-not $script:OxideShip) { return }
    $now = Get-OxideOpsTime
    if ($script:OxideShip.Step) {
        $stepConclusion = if ($Conclusion -eq 'success') { 'success' } else { 'failure' }
        Send-OxideShipEvent @{ type = 'step'; step = @{ name = $script:OxideShip.Step; status = 'completed'; conclusion = $stepConclusion; completedAt = $now } }
    }
    $fields = @{ type = 'end'; conclusion = $Conclusion }
    if ($ReleaseId) { $fields.releaseId = $ReleaseId }
    if ($Where) { $fields.where = $Where }
    if ($Message) { $fields.error = $Message.Substring(0, [Math]::Min(500, $Message.Length)) }
    Send-OxideShipEvent $fields
    $script:OxideShip = $null
}

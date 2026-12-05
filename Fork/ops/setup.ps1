# Sets up, or brings up to date, Oxide Operations in your Cloudflare account and GitHub repository. Safe to run again.
#
#   .\Fork\ops\setup.ps1                                  creates or updates everything that needs no input from you
#   .\Fork\ops\setup.ps1 -GitHubToken                     also asks for the read-only GitHub token (hidden input)
#   .\Fork\ops\setup.ps1 -AccessTeam myteam -AccessAud <tag>   turns the page on, behind Cloudflare Access
#
# What it does: makes the D1 database oxide-ops and applies its migrations; writes the private configuration
# %USERPROFILE%\.oxide\publish\ops-wrangler.toml; deploys the Worker; sets its secrets (the webhook secret and the
# ingest token, made here once and kept DPAPI-encrypted beside the configuration; FEED_TOKENS, from feed-tokens.txt);
# creates or updates the GitHub webhook; and points this PC's Oxide check-ins at the Worker. No secret is printed.
# See Fork/ops/README.md.

[CmdletBinding()]
param(
    [switch] $GitHubToken,
    [string] $AccessTeam = '',
    [string] $AccessAud = '',
    [string] $Repository = '4kmal/rust-browser',
    [switch] $SkipWebhook
)

$ErrorActionPreference = 'Stop'
$ops = $PSScriptRoot
$repo = Split-Path -Parent (Split-Path -Parent $ops)
$publish = Join-Path $env:USERPROFILE '.oxide\publish'
$feedConfig = Join-Path $publish 'wrangler.toml'
$opsConfig = Join-Path $publish 'ops-wrangler.toml'
$wrangler = @('--yes', 'wrangler@4.151.3')
Add-Type -AssemblyName System.Security

function Step([string] $what) { Write-Host "== $what" }

# Wrangler may print notes around the JSON it was asked for.
function ConvertFrom-WranglerJson([string[]] $output) {
    $text = $output -join "`n"
    $start = $text.IndexOf('[')
    $end = $text.LastIndexOf(']')
    if ($start -lt 0 -or $end -lt $start) { throw "wrangler did not answer with JSON:`n$text" }
    # NB: Windows PowerShell's ConvertFrom-Json hands an array on as one object; each item goes on by itself here.
    $parsed = $text.Substring($start, $end - $start + 1) | ConvertFrom-Json
    foreach ($item in $parsed) { $item }
}

function Invoke-Wrangler([string[]] $arguments) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    # NB: npx.cmd, not npx: npm's PowerShell shim for npx rebuilds its arguments from the line that called it, and
    #     from inside a function it cuts them wrong (npm then runs "px").
    try { $output = & npx.cmd @wrangler @arguments 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $previous }
    if ($LASTEXITCODE -ne 0) { throw "wrangler $($arguments[0..1] -join ' ') failed:`n$($output -join "`n")" }
    return $output
}

# Runs a program with `secret` on its standard input, so that the secret is never on a command line or on screen.
function Invoke-WithInput([string] $file, [string] $arguments, [string] $secret) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $file
    $info.Arguments = $arguments
    $info.UseShellExecute = $false
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    # NB: The process's input writer takes the console's input encoding, and writes its byte-order mark the moment the
    #     process starts when that is UTF-8; the mark would become part of the secret. So the encoding has no mark
    #     while the process starts, and the bytes go on the stream itself.
    $savedEncoding = [Console]::InputEncoding
    try {
        [Console]::InputEncoding = New-Object Text.UTF8Encoding $false
        $process = [System.Diagnostics.Process]::Start($info)
    } finally {
        [Console]::InputEncoding = $savedEncoding
    }
    $bytes = (New-Object Text.UTF8Encoding $false).GetBytes($secret)
    $process.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length)
    $process.StandardInput.BaseStream.Flush()
    $process.StandardInput.BaseStream.Close()
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) { throw "$file $($arguments.Split(' ')[0..3] -join ' ') failed: $($err.Result)" }
    return $out.Result
}

function Set-WorkerSecret([string] $name, [string] $value) {
    Invoke-WithInput 'cmd.exe' "/d /c npx --yes wrangler@4.151.3 secret put $name --config `"$opsConfig`"" $value | Out-Null
    Write-Host "   secret $name set"
}

function New-Secret {
    $bytes = New-Object byte[] 32
    [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    return [Convert]::ToBase64String($bytes).TrimEnd('=').Replace('+', '-').Replace('/', '_')
}

# A secret made once and kept beside the configuration, encrypted with DPAPI for this Windows user.
function Get-KeptSecret([string] $fileName) {
    $path = Join-Path $publish $fileName
    if (Test-Path $path) {
        $protected = [Convert]::FromBase64String((Get-Content $path -Raw).Trim())
        return [Text.Encoding]::UTF8.GetString([Security.Cryptography.ProtectedData]::Unprotect($protected, $null, 'CurrentUser'))
    }
    $secret = New-Secret
    $protected = [Security.Cryptography.ProtectedData]::Protect([Text.Encoding]::UTF8.GetBytes($secret), $null, 'CurrentUser')
    Set-Content -Path $path -Value ([Convert]::ToBase64String($protected)) -Encoding ascii
    return $secret
}

function Get-Sha256([string] $text) {
    -join ([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($text)) | ForEach-Object { $_.ToString('x2') })
}

if (-not (Test-Path $feedConfig)) { throw "$feedConfig does not exist; set up the cloud feed first (Fork/stable/README.md, ""The cloud feed"")." }
# Wrangler runs from the folder that holds its configuration, as oxide-release runs it.
Push-Location $publish
try {
$accountId = (Select-String -Path $feedConfig -Pattern '^account_id\s*=\s*"([0-9a-f]{32})"' | Select-Object -First 1).Matches[0].Groups[1].Value

Step 'Checking the wrangler login'
Invoke-Wrangler @('whoami') | Out-Null

Step 'The D1 database'
$databases = ConvertFrom-WranglerJson (Invoke-Wrangler @('d1', 'list', '--json'))
$database = $databases | Where-Object { $_.name -eq 'oxide-ops' } | Select-Object -First 1
if (-not $database) {
    Invoke-Wrangler @('d1', 'create', 'oxide-ops') | Out-Null
    $database = ConvertFrom-WranglerJson (Invoke-Wrangler @('d1', 'list', '--json')) | Where-Object { $_.name -eq 'oxide-ops' } | Select-Object -First 1
    Write-Host '   made oxide-ops'
} else {
    Write-Host '   oxide-ops exists'
}
if (-not $database -or $database.uuid -notmatch '^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$') {
    throw 'Could not find the id of the D1 database oxide-ops.'
}

Step 'The configuration'
$existing = if (Test-Path $opsConfig) { Get-Content $opsConfig -Raw } else { '' }
if (-not $AccessTeam -and $existing -match 'ACCESS_TEAM_DOMAIN = "([a-z0-9-]+)\.cloudflareaccess\.com"') { $AccessTeam = $Matches[1] }
if (-not $AccessAud -and $existing -match 'ACCESS_AUD = "([0-9a-f]{64})"') { $AccessAud = $Matches[1] }
$forward = { param($path) $path.Replace('\', '/') }
$config = (Get-Content (Join-Path $ops 'wrangler.example.toml') -Raw)
$config = $config.Replace('main = "src/worker.js"', "main = `"$(& $forward (Join-Path $ops 'src\worker.js'))`"")
$config = $config.Replace('directory = "public"', "directory = `"$(& $forward (Join-Path $ops 'public'))`"")
$config = $config.Replace('migrations_dir = "migrations"', "migrations_dir = `"$(& $forward (Join-Path $ops 'migrations'))`"")
$config = $config.Replace('<your Cloudflare account id>', $accountId).Replace('<made by setup.ps1>', $database.uuid)
$config = $config.Replace('GITHUB_REPOSITORY = "4kmal/rust-browser"', "GITHUB_REPOSITORY = `"$Repository`"")
if ($AccessTeam) { $config = $config.Replace('<team>.cloudflareaccess.com', "$AccessTeam.cloudflareaccess.com") }
if ($AccessAud) { $config = $config.Replace("<the Access application's audience tag>", $AccessAud) }
$header = "# Oxide Operations: the real configuration, made by Fork/ops/setup.ps1 from Fork/ops/wrangler.example.toml. Not in the repository.`n"
Set-Content -Path $opsConfig -Value ($header + $config) -Encoding ascii
Write-Host "   $opsConfig"

Step 'The database schema'
Invoke-Wrangler @('d1', 'migrations', 'apply', 'oxide-ops', '--remote', '--config', $opsConfig) | Out-Null

Step 'Deploying the Worker'
$deployOutput = Invoke-Wrangler @('deploy', '--config', $opsConfig)
$url = ($deployOutput | Select-String -Pattern 'https://oxide-ops\.[a-z0-9-]+\.workers\.dev' | Select-Object -First 1).Matches[0].Value
if (-not $url) { throw "Could not find the Worker's address in wrangler's output." }
Set-Content -Path (Join-Path $publish 'ops-url.txt') -Value $url -Encoding ascii
Write-Host '   deployed'

Step 'Secrets'
$webhookSecret = Get-KeptSecret 'ops-webhook.dpapi'
Set-WorkerSecret 'GITHUB_WEBHOOK_SECRET' $webhookSecret
Set-WorkerSecret 'OPS_INGEST_TOKEN_SHA256' (Get-Sha256 (Get-KeptSecret 'ops-ingest.dpapi'))
$tokens = Join-Path $publish 'feed-tokens.txt'
if (Test-Path $tokens) {
    $list = (Get-Content $tokens | Where-Object { $_ -match '^[A-Za-z0-9._-]+=[0-9a-f]{64}$' }) -join ','
    if ($list) { Set-WorkerSecret 'FEED_TOKENS' $list }
}
if ($GitHubToken) {
    $secure = Read-Host -AsSecureString 'Paste the fine-grained GitHub token (read-only, rust-browser only)'
    $plain = [Runtime.InteropServices.Marshal]::PtrToStringBSTR([Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure))
    if ($plain.Length -lt 20) { throw 'That does not look like a token.' }
    Set-WorkerSecret 'GITHUB_TOKEN' $plain
    $plain = $null
}

if (-not $SkipWebhook) {
    Step 'The GitHub webhook'
    $hookUrl = "$url/hooks/github"
    $hooks = gh api "repos/$Repository/hooks" | ConvertFrom-Json
    $hook = $hooks | Where-Object { $_.config.url -eq $hookUrl } | Select-Object -First 1
    $body = @{ name = 'web'; active = $true; events = @('workflow_run', 'workflow_job', 'push'); config = @{ url = $hookUrl; content_type = 'json'; insecure_ssl = '0'; secret = $webhookSecret } } | ConvertTo-Json -Depth 4 -Compress
    if ($hook) {
        Invoke-WithInput 'gh' "api -X PATCH repos/$Repository/hooks/$($hook.id) --input -" $body | Out-Null
        Write-Host "   updated webhook $($hook.id)"
    } else {
        $created = Invoke-WithInput 'gh' "api -X POST repos/$Repository/hooks --input -" $body | ConvertFrom-Json
        $hook = $created
        Write-Host "   created webhook $($hook.id)"
    }
    gh api -X POST "repos/$Repository/hooks/$($hook.id)/pings" | Out-Null
}

Step "This PC's check-ins"
$releaseTool = Join-Path $repo 'Build\stable-tools\release\oxide-release.exe'
if ((Test-Path $releaseTool) -and (Test-Path (Join-Path $env:LOCALAPPDATA 'Programs\Oxide\stable\cloud-feed.json'))) {
    & $releaseTool checkin-url --set "$url/ingest/checkin" | Out-Null
    Write-Host '   this PC checks in after its next update check (once its launcher is new enough)'
} else {
    Write-Host '   skipped: no installed Oxide with a cloud feed on this PC'
}

} finally {
    Pop-Location
}

$teamText = if ($AccessTeam) { "$AccessTeam.cloudflareaccess.com" } else { 'not set' }
Write-Host ''
Write-Host "Oxide Operations is deployed. Cloudflare Access: $teamText." -ForegroundColor Green
if (-not $AccessTeam -or -not $AccessAud) {
    Write-Host 'The page stays closed until Cloudflare Access is set up; see Fork/ops/README.md, "Cloudflare Access".'
}

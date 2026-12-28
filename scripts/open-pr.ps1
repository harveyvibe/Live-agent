param(
  [string]$Base = "",
  [string]$Title = "",
  [string]$Preset = "windows-mingw-release",
  [switch]$SkipVerify,
  [switch]$Draft
)

$ErrorActionPreference = "Stop"

function Invoke-Git {
  param([string[]]$GitArgs)
  $out = & git @GitArgs 2>&1
  if ($LASTEXITCODE -ne 0) {
    throw "git $($GitArgs -join ' ') failed with exit code ${LASTEXITCODE}:`n$out"
  }
  return ($out | Out-String).Trim()
}

$branch = Invoke-Git -GitArgs @("branch", "--show-current")
if ([string]::IsNullOrWhiteSpace($branch)) {
  throw "Detached HEAD detected. Checkout a feature branch (e.g. feat/my-change) before opening a PR."
}
if ($branch -eq "main" -or $branch -eq "master") {
  throw "Refusing to open a PR directly from '$branch'. Create a feature branch first (e.g. git checkout -b feat/my-change)."
}

$dirty = (& git status --porcelain | Out-String).Trim()
if (-not [string]::IsNullOrWhiteSpace($dirty)) {
  throw "Working tree has uncommitted changes. Commit or resolve them before opening a PR:`n$dirty"
}

if (-not $SkipVerify) {
  Write-Host "==> Running Windows Verification Gate ($Preset)..." -ForegroundColor Cyan
  & powershell -ExecutionPolicy Bypass -File "scripts\ci.ps1" -Preset $Preset
  if ($LASTEXITCODE -ne 0) {
    throw "Verification gate failed (exit code $LASTEXITCODE). Fix errors before opening a PR."
  }
}

Write-Host "==> Checking GitHub CLI authentication..." -ForegroundColor Cyan
& gh auth status 2>&1 | Out-Host
if ($LASTEXITCODE -ne 0) {
  throw "GitHub CLI is not authenticated. Run 'gh auth login' or 'gh auth switch'."
}

if ([string]::IsNullOrWhiteSpace($Base)) {
  $detected = & gh repo view --json defaultBranchRef --jq ".defaultBranchRef.name" 2>$null
  if ($LASTEXITCODE -eq 0 -and -not [string]::IsNullOrWhiteSpace($detected)) {
    $Base = $detected.Trim()
  } else {
    $Base = "main"
  }
}

Write-Host "==> Pushing branch '$branch' to origin..." -ForegroundColor Cyan
& git push -u origin HEAD
if ($LASTEXITCODE -ne 0) {
  throw "git push failed with exit code $LASTEXITCODE."
}

$existingUrl = (& gh pr list --head $branch --state open --json url --jq ".[0].url" 2>$null | Out-String).Trim()
if (-not [string]::IsNullOrWhiteSpace($existingUrl)) {
  Write-Host "Open PR already exists: $existingUrl" -ForegroundColor Green
  exit 0
}

if ([string]::IsNullOrWhiteSpace($Title)) {
  $Title = Invoke-Git -GitArgs @("log", "-1", "--pretty=%s")
}

$commits = (& git log "origin/$Base..HEAD" --pretty=format:"- %s (%h)" 2>$null | Out-String).Trim()
if ([string]::IsNullOrWhiteSpace($commits)) {
  $commits = "- $Title"
}

$verifyMark = if ($SkipVerify) { " " } else { "x" }
$body = @"
## Summary
- Automated Pull Request from branch ``$branch`` into ``$Base``.

## Changes
$commits

## Verification
- [$verifyMark] ``powershell -ExecutionPolicy Bypass -File scripts\ci.ps1 -Preset $Preset``
- [ ] Windows CI checks (``lint-and-format``, ``build-windows-msvc``, ``build-windows-mingw``) green
- [ ] No ``build/``, ``dist/``, or secret files staged
"@

$tmp = [System.IO.Path]::GetTempFileName()
try {
  [System.IO.File]::WriteAllText($tmp, $body, [System.Text.UTF8Encoding]::new($false))
  $prArgs = @("pr", "create", "--base", $Base, "--head", $branch, "--title", $Title, "--body-file", $tmp)
  if ($Draft) {
    $prArgs += "--draft"
  }
  Write-Host "==> Creating Pull Request against '$Base'..." -ForegroundColor Cyan
  & gh @prArgs
  if ($LASTEXITCODE -ne 0) {
    throw "gh pr create failed with exit code $LASTEXITCODE."
  }
} finally {
  Remove-Item $tmp -Force -ErrorAction SilentlyContinue
}

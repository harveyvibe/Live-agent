<#
.SYNOPSIS
  Builds the portable ZIP. Used by scripts/ci.ps1 and the release workflow, so that both ship the
  same files.
#>
param(
  [Parameter(Mandatory = $true)][string]$ExePath,
  [Parameter(Mandatory = $true)][string]$Version
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$distDir = Join-Path $repoRoot "dist"
$stageDir = Join-Path $distDir "portable-stage"
$zipPath = Join-Path $distDir "LiveAgent-v$Version-win64-portable.zip"

if (Test-Path $stageDir) {
  Remove-Item $stageDir -Recurse -Force
}
try {
  $voiceDir = Join-Path $stageDir "voice"
  $scriptsDir = Join-Path $stageDir "scripts"
  New-Item -ItemType Directory -Path $voiceDir, $scriptsDir -Force | Out-Null

  Copy-Item $ExePath -Destination $stageDir
  foreach ($file in @("README.md", "LICENSE", "CHANGELOG.md")) {
    Copy-Item (Join-Path $repoRoot $file) -Destination $stageDir
  }

  # Every module, so that one added later cannot be forgotten. The Python environment and the
  # models are created on the user's machine by setup-voice.ps1.
  $voiceSource = Join-Path $repoRoot "voice"
  Get-ChildItem (Join-Path $voiceSource "*.py") -Exclude "test_*.py" |
    Copy-Item -Destination $voiceDir
  Copy-Item (Join-Path $voiceSource "requirements.txt") -Destination $voiceDir
  Copy-Item (Join-Path $voiceSource "README.md") -Destination $voiceDir
  Copy-Item (Join-Path $repoRoot "scripts\setup-voice.ps1") -Destination $scriptsDir

  # Fails when the packaged server cannot find one of its own modules.
  $python = Get-Command python -ErrorAction SilentlyContinue
  if ($python) {
    & $python.Source -B (Join-Path $voiceDir "server.py") --help | Out-Null
    if ($LASTEXITCODE -ne 0) {
      throw "The packaged voice server does not start."
    }
  } else {
    Write-Warning "Python not found; the packaged voice server was not checked."
  }

  if (Test-Path $zipPath) {
    Remove-Item $zipPath -Force
  }
  Compress-Archive -Path (Join-Path $stageDir "*") -DestinationPath $zipPath -Force
} finally {
  if (Test-Path $stageDir) {
    Remove-Item $stageDir -Recurse -Force
  }
}
Write-Host "Created: $zipPath"

param(
  [string]$Python = "",
  [switch]$UseUv,
  [switch]$DownloadModels,
  [switch]$ForceRecreate,
  [string]$ModelsDir = ""
)

$ErrorActionPreference = "Stop"

# Ensure TLS 1.2 for GitHub release downloads in Windows PowerShell 5.1
try {
  [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {
  # Ignore if already configured by OS defaults
}

$RepoRoot = Split-Path -Parent $PSScriptRoot
$VoiceDir = Join-Path $RepoRoot "voice"
$VenvDir = Join-Path $VoiceDir ".venv"
$RequirementsPath = Join-Path $VoiceDir "requirements.txt"
if ([string]::IsNullOrWhiteSpace($ModelsDir)) {
  $ModelsDir = Join-Path $VoiceDir "models"
}

$KokoroReleaseBase = "https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.0"
$KokoroFiles = @(
  @{ Name = "kokoro-v1.0.onnx"; Url = "$KokoroReleaseBase/kokoro-v1.0.onnx" },
  @{ Name = "voices-v1.0.bin"; Url = "$KokoroReleaseBase/voices-v1.0.bin" }
)

function Resolve-PythonCommand {
  param([string]$Requested)

  if (-not [string]::IsNullOrWhiteSpace($Requested)) {
    return @{ Exe = $Requested; Prefix = @() }
  }

  $pythonCmd = Get-Command python -ErrorAction SilentlyContinue
  if ($pythonCmd) {
    return @{ Exe = $pythonCmd.Source; Prefix = @() }
  }

  $pyCmd = Get-Command py -ErrorAction SilentlyContinue
  if ($pyCmd) {
    return @{ Exe = $pyCmd.Source; Prefix = @("-3") }
  }

  throw "Python 3.10+ was not found on PATH. Install Python from https://www.python.org/downloads/ or pass -Python <path>."
}

function Invoke-Checked {
  param(
    [string]$Executable,
    [string[]]$Arguments
  )
  & $Executable @Arguments
  if ($LASTEXITCODE -ne 0) {
    throw "Command failed with exit code ${LASTEXITCODE}: $Executable $($Arguments -join ' ')"
  }
}

function Download-ModelFile {
  param(
    [string]$Url,
    [string]$Destination
  )

  if ((Test-Path $Destination) -and ((Get-Item $Destination).Length -gt 0)) {
    Write-Host "  [skip] Already exists: $Destination" -ForegroundColor DarkGray
    return
  }

  $parent = Split-Path -Parent $Destination
  if (-not (Test-Path $parent)) {
    New-Item -ItemType Directory -Path $parent -Force | Out-Null
  }

  $partPath = "$Destination.part"
  if (Test-Path $partPath) {
    Remove-Item -Path $partPath -Force
  }

  Write-Host "  [download] $Url" -ForegroundColor Cyan
  try {
    $curlCmd = Get-Command curl.exe -ErrorAction SilentlyContinue
    if ($curlCmd) {
      & $curlCmd.Source -L --fail --progress-bar -A "LiveAgent-Voice-Setup/1.0" -o $partPath $Url
      if ($LASTEXITCODE -ne 0) {
        throw "curl.exe failed with exit code $LASTEXITCODE"
      }
    } else {
      $prevProgress = $ProgressPreference
      $ProgressPreference = "SilentlyContinue"
      try {
        Invoke-WebRequest -Uri $Url -OutFile $partPath -UseBasicParsing -Headers @{ "User-Agent" = "LiveAgent-Voice-Setup/1.0" }
      } finally {
        $ProgressPreference = $prevProgress
      }
    }
    if (-not (Test-Path $partPath) -or ((Get-Item $partPath).Length -eq 0)) {
      throw "Downloaded file was empty: $Url"
    }
    Move-Item -Path $partPath -Destination $Destination -Force
    Write-Host "  [ok] Saved to $Destination" -ForegroundColor Green
  } catch {
    if (Test-Path $partPath) {
      Remove-Item -Path $partPath -Force -ErrorAction SilentlyContinue
    }
    throw "Failed to download $Url : $_"
  }
}

Write-Host "==> LiveAgent Voice Sidecar Setup (CPU ONNX, torch-free)" -ForegroundColor Cyan
Write-Host "    Repository : $RepoRoot"
Write-Host "    Venv       : $VenvDir"
Write-Host "    Models Dir : $ModelsDir"

if (-not (Test-Path $RequirementsPath)) {
  throw "Missing requirements file: $RequirementsPath"
}

$uvCmd = Get-Command uv -ErrorAction SilentlyContinue
$usingUv = $false
if ($UseUv) {
  if ($uvCmd) {
    $usingUv = $true
    Write-Host "==> Using 'uv' ($($uvCmd.Source))" -ForegroundColor Cyan
  } else {
    Write-Warning "-UseUv was specified, but 'uv' is not installed on PATH. Falling back to 'python -m venv' + pip."
  }
}

if ($ForceRecreate -and (Test-Path $VenvDir)) {
  Write-Host "==> Removing existing virtual environment (-ForceRecreate)..." -ForegroundColor Yellow
  Remove-Item -Path $VenvDir -Recurse -Force
}

$VenvPython = Join-Path $VenvDir "Scripts\python.exe"

if (-not (Test-Path $VenvPython)) {
  Write-Host "==> Creating virtual environment in voice\.venv..." -ForegroundColor Cyan
  if ($usingUv) {
    $uvArgs = @("venv", $VenvDir)
    if (-not [string]::IsNullOrWhiteSpace($Python)) {
      $uvArgs += @("--python", $Python)
    }
    Invoke-Checked -Executable $uvCmd.Source -Arguments $uvArgs
  } else {
    $pySpec = Resolve-PythonCommand -Requested $Python
    $pyExe = $pySpec.Exe
    $pyPrefix = @($pySpec.Prefix)
    Write-Host "    Python executable: $pyExe $($pyPrefix -join ' ')" -ForegroundColor DarkGray
    Invoke-Checked -Executable $pyExe -Arguments ($pyPrefix + @("--version"))
    Invoke-Checked -Executable $pyExe -Arguments ($pyPrefix + @("-m", "venv", $VenvDir))
  }
} else {
  Write-Host "==> Reusing existing virtual environment: $VenvDir" -ForegroundColor Green
}

if (-not (Test-Path $VenvPython)) {
  throw "Virtual environment creation failed: expected $VenvPython"
}

Write-Host "==> Installing Python packages from voice\requirements.txt..." -ForegroundColor Cyan
if ($usingUv) {
  Invoke-Checked -Executable $uvCmd.Source -Arguments @("pip", "install", "--python", $VenvPython, "-r", $RequirementsPath)
} else {
  Invoke-Checked -Executable $VenvPython -Arguments @("-m", "pip", "install", "--upgrade", "pip")
  Invoke-Checked -Executable $VenvPython -Arguments @("-m", "pip", "install", "-r", $RequirementsPath)
}

$nvidiaSmi = Get-Command nvidia-smi -ErrorAction SilentlyContinue
if ($nvidiaSmi) {
  try {
    & $nvidiaSmi.Source --query-gpu=name --format=csv,noheader *> $null
    if ($LASTEXITCODE -eq 0) {
      Write-Host "==> NVIDIA GPU detected: installing nvidia-cublas-cu12 for fast CUDA Whisper STT..." -ForegroundColor Cyan
      if ($usingUv) {
        Invoke-Checked -Executable $uvCmd.Source -Arguments @("pip", "install", "--python", $VenvPython, "nvidia-cublas-cu12>=12.4,<13")
      } else {
        Invoke-Checked -Executable $VenvPython -Arguments @("-m", "pip", "install", "nvidia-cublas-cu12>=12.4,<13")
      }
    }
  } catch {
    Write-Warning "Skipping optional CUDA cuBLAS runtime install ($_); Whisper will run on CPU int8."
  }
}

if (-not (Test-Path $ModelsDir)) {
  New-Item -ItemType Directory -Path $ModelsDir -Force | Out-Null
}

Write-Host "==> Downloading live-mode models (Vietnamese + English, ~300 MB)..." -ForegroundColor Cyan
$FetchLive = "import sys, pathlib; sys.path.insert(0, sys.argv[1]); import fast_engines as f; [f.ensure_model(pathlib.Path(sys.argv[2]), name) for name in f.ARCHIVES]"
Invoke-Checked -Executable $VenvPython -Arguments @("-c", $FetchLive, $VoiceDir, $ModelsDir)

if ($DownloadModels) {
  Write-Host "==> Pre-downloading Kokoro ONNX v1.0 model files into $ModelsDir..." -ForegroundColor Cyan
  foreach ($item in $KokoroFiles) {
    $targetPath = Join-Path $ModelsDir $item.Name
    Download-ModelFile -Url $item.Url -Destination $targetPath
  }
} else {
  Write-Host "==> Skipping Kokoro model pre-download (pass -DownloadModels to pre-fetch now; server.py also auto-downloads on first Kokoro TTS request)." -ForegroundColor DarkGray
}

Write-Host "==> Running sidecar unit tests..." -ForegroundColor Cyan
$TestFile = Join-Path $VoiceDir "test_server.py"
if (Test-Path $TestFile) {
  Invoke-Checked -Executable $VenvPython -Arguments @("-m", "unittest", $TestFile, "-v")
}

Write-Host ""
Write-Host "Voice Sidecar setup complete!" -ForegroundColor Green
Write-Host ""
Write-Host "Next steps:" -ForegroundColor Cyan
Write-Host "  1. Start the local Voice Sidecar:"
Write-Host "     & `"$VenvPython`" `"$(Join-Path $VoiceDir 'server.py')`" --host 127.0.0.1 --models-dir `"$ModelsDir`""
Write-Host ""
Write-Host "  2. Verify health in another PowerShell window:"
$voicePort = if ($env:VOICE_PORT) { $env:VOICE_PORT } else { 31700 }
Write-Host "     Invoke-RestMethod http://127.0.0.1:$voicePort/health"
Write-Host ""
Write-Host "  3. (Optional) Pre-download Kokoro models later:"
Write-Host "     powershell -ExecutionPolicy Bypass -File scripts\setup-voice.ps1 -DownloadModels"

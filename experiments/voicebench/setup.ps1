# Run from a MinGW UCRT64 PowerShell with uv, CMake, Ninja, Git and Ollama.
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
Push-Location $root
try {
    $fork = 'experiments/pipecat'
    $rev = '7d96b511273d93a84ba1a1c762a89ea3a70477e1'
    if (-not (Test-Path "$fork/.git")) {
        git clone --no-checkout --depth 1 https://github.com/harveyvibe/pipecat.git $fork
        if ($LASTEXITCODE) { throw 'Clone failed' }
        git -C $fork fetch --depth 1 origin $rev
        if ($LASTEXITCODE) { throw 'Pipecat fetch failed' }
        git -C $fork switch -c live-agent $rev
        if ($LASTEXITCODE) { throw 'Pipecat checkout failed' }
        git -C $fork remote add upstream https://github.com/pipecat-ai/pipecat.git
    }
    if ((git -C $fork rev-parse HEAD) -ne $rev) {
        throw "Existing fork differs from $rev. Left it untouched."
    }
    $py = '.cache/pcenv/Scripts/python.exe'
    if (-not (Test-Path $py)) {
        uv venv --python 3.11 .cache/pcenv
        if ($LASTEXITCODE) { throw 'Environment creation failed' }
    }
    uv pip install --python $py -e $fork httpx==0.29.0
    if ($LASTEXITCODE) { throw 'Pipecat installation failed' }
    cmake --preset windows-mingw-release
    if ($LASTEXITCODE) { throw 'CMake configuration failed' }
    cmake --build build/windows-mingw-release --target voice_bench -j 3
    if ($LASTEXITCODE) { throw 'Native probe build failed' }
} finally {
    Pop-Location
}

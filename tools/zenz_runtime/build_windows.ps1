# Run with the same compiler, Qt and dictionary prerequisites as the MSI job.
$ErrorActionPreference = 'Stop'
Push-Location (Join-Path $PSScriptRoot '..\..\src')
try {
    python ..\tools\zenz_runtime\fetch_model.py
    if ($LASTEXITCODE) { throw 'Curren model acquisition failed' }
    bazelisk clean
    if ($LASTEXITCODE) { throw 'Bazel clean failed' }
    bazelisk build --config release_build package
    if ($LASTEXITCODE) { throw 'MSI build failed' }
} finally {
    Pop-Location
}

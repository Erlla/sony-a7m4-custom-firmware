$ErrorActionPreference = "Stop"
$ToolRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = Split-Path -Parent (Split-Path -Parent $ToolRoot)
$WorkRoot = if ($env:SA07_AF_WORK_ROOT) { $env:SA07_AF_WORK_ROOT } else { Join-Path $RepoRoot "build\af_trainer" }
$VenvDir  = Join-Path $WorkRoot ".venv"

New-Item -ItemType Directory -Force -Path $WorkRoot | Out-Null
Write-Host "[1/3] Creating virtual environment at $VenvDir ..."
if (-not (Test-Path $VenvDir)) {
    python -m venv $VenvDir
}

$Pip = Join-Path $VenvDir "Scripts\pip.exe"
$Py  = Join-Path $VenvDir "Scripts\python.exe"

Write-Host "[2/3] Installing PyTorch (CUDA 12.6) ..."
& $Pip install --upgrade pip
& $Pip install torch torchvision --index-url https://download.pytorch.org/whl/cu126

Write-Host "[3/3] Installing dataset & training dependencies ..."
& $Pip install -r (Join-Path $ToolRoot "requirements.txt")

Write-Host "Verifying GPU availability:"
& $Py -c "import torch; print('PyTorch:', torch.__version__, 'CUDA:', torch.cuda.is_available(), torch.cuda.get_device_name(0) if torch.cuda.is_available() else 'CPU')"

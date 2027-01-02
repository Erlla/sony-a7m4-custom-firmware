<#
.SYNOPSIS
  Set up Python CUDA (Blackwell sm_120 / cu128) environment for SA07 5-subject AF training.
.DESCRIPTION
  Creates sa07-af-training\work\.venv using uv (falling back to python -m venv),
  installs PyTorch + torchvision from the official cu128 wheel index (required for
  NVIDIA GeForce RTX 5060 Ti Blackwell sm_120), installs training/dataset/verification
  packages, and runs an end-to-end GPU matmul + conv2d + backward verification pass.
#>
$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot    = Split-Path -Parent $ProjectRoot
$WorkRoot    = if ($env:SA07_AF_WORK_ROOT) { $env:SA07_AF_WORK_ROOT } else { Join-Path $ProjectRoot "work" }
$VenvDir     = Join-Path $WorkRoot ".venv"
$Py          = Join-Path $VenvDir "Scripts\python.exe"

New-Item -ItemType Directory -Force -Path $WorkRoot | Out-Null
$GitIgnore = Join-Path $WorkRoot ".gitignore"
if (-not (Test-Path $GitIgnore)) {
    Set-Content -Path $GitIgnore -Value "*`n" -Encoding Ascii
}

$UvCmd = Get-Command uv -ErrorAction SilentlyContinue

Write-Host "[1/4] Creating/checking virtual environment at $VenvDir ..."
if (-not (Test-Path $Py)) {
    if ($UvCmd) {
        & uv venv $VenvDir --python 3.12
    } else {
        & python -m venv $VenvDir
    }
    if ($LASTEXITCODE -ne 0) { throw "Failed to create venv at $VenvDir" }
}

$TorchIndex  = if ($env:PYTORCH_CU128_INDEX) { $env:PYTORCH_CU128_INDEX } else { "https://download.pytorch.org/whl/cu128" }

Write-Host "[2/4] Installing PyTorch + torchvision (CUDA 12.8 / cu128 for Blackwell sm_120 from $TorchIndex) ..."
if ($UvCmd) {
    & uv pip install --python $Py --index-url $TorchIndex torch torchvision
} else {
    & $Py -m pip install --upgrade pip
    & $Py -m pip install --index-url $TorchIndex torch torchvision
}
if ($LASTEXITCODE -ne 0) { throw "Failed to install PyTorch cu128" }

$Pkgs = @(
    "setuptools<82",
    "numpy>=1.26.0",
    "pillow>=10.0.0",
    "scipy>=1.13.0",
    "scikit-learn>=1.5.0",
    "tqdm>=4.66.0",
    "opencv-python-headless>=4.9.0",
    "requests>=2.31.0",
    "safetensors>=0.4.0",
    "huggingface_hub>=0.24.0",
    "pyyaml>=6.0.1",
    "albumentations>=1.4.0",
    "matplotlib>=3.8.0",
    "onnx>=1.16.0"
)

Write-Host "[3/4] Installing scientific, dataset, and verification dependencies ..."
if ($UvCmd) {
    & uv pip install --python $Py @Pkgs
} else {
    & $Py -m pip install @Pkgs
}
if ($LASTEXITCODE -ne 0) { throw "Failed to install Python dependencies" }

Write-Host "[4/4] Verifying PyTorch CUDA sm_120 matmul + conv2d + backward pass ..."
& $Py -c @"
import torch, torch.nn as nn
print('Python:', __import__('sys').version.split()[0])
print('PyTorch:', torch.__version__, 'CUDA:', torch.version.cuda, 'cuDNN:', torch.backends.cudnn.version())
assert torch.cuda.is_available(), 'CUDA not available!'
dev = torch.device('cuda:0')
props = torch.cuda.get_device_properties(dev)
print(f'GPU: {props.name} | cc={props.major}.{props.minor} | vram={props.total_memory / (1024**3):.2f} GiB')
print('Arch list:', torch.cuda.get_arch_list())
a = torch.randn(512, 512, device=dev, requires_grad=True)
b = torch.randn(512, 512, device=dev, requires_grad=True)
c = (a @ b).sum()
c.backward()
conv = nn.Conv2d(16, 32, kernel_size=3, padding=1).to(dev)
x = torch.randn(8, 16, 64, 64, device=dev, requires_grad=True)
y = conv(x).pow(2).mean()
y.backward()
torch.cuda.synchronize()
print(f'PASS matmul_grad={a.grad.abs().mean().item():.4f} conv2d_loss={y.item():.4f} conv_grad={conv.weight.grad.abs().mean().item():.4f}')
"@
if ($LASTEXITCODE -ne 0) { throw "CUDA sm_120 verification failed!" }

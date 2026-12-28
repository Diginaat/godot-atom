#requires -Version 5.1
<#
.SYNOPSIS
Builds Godot with the Atom renderer from source: downloads O3DE, applies the changes in o3de.patch, builds the parts of Atom
that Godot needs, prepares its shaders, and builds the Godot editor. See README.md for what has to be installed.
.PARAMETER WorkDir
Where O3DE is downloaded and built. Keep the path short, without spaces: O3DE has long file names. The result uses this folder,
so do not delete it afterwards.
.PARAMETER CSharp
Build Godot with support for C#. Needs the .NET SDK.
.PARAMETER Python
Python 3.9 or newer, used to build Godot.
.PARAMETER Jobs
How many files are compiled at once. Use fewer when the PC runs out of memory.
#>
param(
    [string]$WorkDir = (Join-Path (Split-Path (Split-Path $PSScriptRoot)) 'godot-atom-o3de'),
    [switch]$CSharp,
    [string]$Python = 'python',
    [int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount - 2)
)
$ErrorActionPreference = 'Stop'
$o3deCommit = 'c72d584e1bf0124cbaa91a8604c72a88fcfdd2fa'
$godot = Split-Path $PSScriptRoot
$started = [Diagnostics.Stopwatch]::StartNew()

function Step([string]$Name) { Write-Host "`n[$($started.Elapsed.ToString('hh\:mm\:ss'))] $Name" -ForegroundColor Cyan }
function Check([string]$What) { if ($LASTEXITCODE) { throw "$What failed (exit code $LASTEXITCODE)." } }
function Copy-Tree([string]$From, [string]$To) {
    robocopy $From $To /E /NFL /NDL /NJH /NJS /NP /MT:8 | Out-Null
    # Robocopy uses exit codes below 8 for success.
    if ($LASTEXITCODE -ge 8) { throw "Copying $From failed (exit code $LASTEXITCODE)." }
}

Step 'Checking the tools'
if ($WorkDir -match '\s') { throw "WorkDir must not contain spaces: $WorkDir" }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'Visual Studio 2022 or 2026 with "Desktop development with C++" is needed.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json | ConvertFrom-Json | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio with "Desktop development with C++" was not found.' }
$generator = switch (([version]$vs.installationVersion).Major) {
    17 { 'Visual Studio 17 2022' }
    18 { 'Visual Studio 18 2026' }
    default { throw "Visual Studio $($vs.installationVersion) is not supported. Use 2022 or 2026." }
}
# The batch file only changes its own process, so its environment is copied into this one.
$lines = cmd /c "call `"$($vs.installationPath)\VC\Auxiliary\Build\vcvars64.bat`" >nul && set"
Check 'vcvars64.bat'
foreach ($line in $lines) {
    $name, $value = $line -split '=', 2
    if ($name) { Set-Item -LiteralPath "env:$name" -Value $value }
}
foreach ($tool in 'git', 'git-lfs', 'cmake', $Python) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool was not found. See atom/README.md." }
}
if ($CSharp -and -not (Get-Command dotnet -ErrorAction SilentlyContinue)) { throw 'The .NET SDK was not found.' }
New-Item -ItemType Directory -Force $WorkDir | Out-Null
$WorkDir = (Resolve-Path -LiteralPath $WorkDir).Path
$o3de = "$WorkDir\o3de"
$build = "$WorkDir\build"
$project = "$WorkDir\project"
$library = "$WorkDir\bin"

Step 'Downloading O3DE'
$applied = "$o3de\.git\atom-patch-applied"
if (-not (Test-Path $applied)) {
    if (-not (Test-Path "$o3de\.git")) { git init --quiet $o3de; Check 'git init' }
    git -C $o3de config core.longpaths true
    git -C $o3de config core.autocrlf false
    git -C $o3de lfs install --local; Check 'git lfs install'
    git -C $o3de fetch --depth 1 https://github.com/o3de/o3de.git $o3deCommit; Check 'Downloading O3DE'
    # Also undoes a patch that was only partly applied.
    git -C $o3de checkout --quiet --force $o3deCommit; Check 'Unpacking O3DE'
    git -C $o3de clean -fdq; Check 'git clean'
    git -C $o3de apply --whitespace=nowarn "$PSScriptRoot\o3de.patch"; Check 'Applying o3de.patch'
    Set-Content $applied $o3deCommit
}

Step 'Configuring O3DE (downloads its packages)'
Copy-Tree "$PSScriptRoot\o3de-project" $project
$slashed = $WorkDir.Replace('\', '/')
cmake -S $project -B $build -G $generator -A x64 "-DCMAKE_MODULE_PATH=$slashed/o3de/cmake" "-DLY_3RDPARTY_PATH=$slashed/3rdparty"
Check 'Configuring O3DE'

Step 'Building the tool that prepares the shaders (the longest step)'
cmake --build $build --config profile --parallel $Jobs --target AssetProcessorBatch; Check 'Building the asset tools'

Step 'Building Atom'
cmake --build $build --config release --parallel $Jobs --target Atom_RHI.Private Atom_RHI_DX12.Private Atom_RPI.Private Atom_Feature_Common Atom_Utils.Static
Check 'Building Atom'

Step 'Preparing the shaders'
# The asset processor writes next to its sources, so it works on a copy.
foreach ($folder in 'Assets', 'Registry', 'Gems') { Copy-Tree "$o3de\$folder" "$WorkDir\assets\$folder" }
Copy-Item "$o3de\engine.json" "$WorkDir\assets" -Force
& "$build\bin\profile\AssetProcessorBatch.exe" "--project-path=$project" "--engine-path=$WorkDir\assets" "--project-cache-path=$project\Cache" --platforms=pc
Check 'Preparing the shaders'

Step 'Building the library that connects Godot and Atom'
New-Item -ItemType Directory -Force $library | Out-Null
Copy-Item "$build\bin\release\*.dll" $library -Force
& "$PSScriptRoot\producer\build.ps1" -O3de $o3de -O3deBuild $build -Output $library

Step 'Building Godot'
$venv = "$WorkDir\python"
if (-not (Test-Path "$venv\Scripts\python.exe")) { & $Python -m venv $venv; Check 'Creating a Python environment' }
$venvPython = "$venv\Scripts\python.exe"
& $venvPython -m pip install --quiet --disable-pip-version-check scons zstandard; Check 'Installing SCons'
$mono = if ($CSharp) { 'yes' } else { 'no' }
$editor = "$godot\bin\godot.windows.editor.x86_64$(if ($CSharp) { '.mono' }).exe"
Push-Location $godot
try {
    & $venvPython misc\scripts\install_d3d12_sdk_windows.py; Check 'Installing the D3D12 packages'
    & $venvPython -m SCons platform=windows target=editor d3d12=yes accesskit=no angle=no "module_mono_enabled=$mono" "-j$Jobs"
    Check 'Building Godot'
    if ($CSharp) {
        & $editor.Replace('.exe', '.console.exe') --headless --generate-mono-glue modules\mono\glue; Check 'Generating the C# API'
        & $venvPython modules\mono\build_scripts\build_assemblies.py --godot-output-dir=bin; Check 'Building the C# API'
    }
} finally {
    Pop-Location
}

Step 'Done'
Write-Host @"
Editor: $editor

To use Atom in a project, put these lines in its project.godot while the editor is closed (or use Project Settings):

[rendering]

renderer/rendering_method="atom"
atom/library_path="$slashed/bin/speed_atom_probe.dll"
atom/engine_path="$slashed/o3de"
atom/project_path="$slashed/project"
"@

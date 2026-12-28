# Builds speed_atom_probe.dll, which draws Godot's 3D scenes with O3DE's Atom. ../build.ps1 calls this.
# Needs Visual Studio with C++, the patched O3DE source and an O3DE build of the same configuration.
param(
    [ValidateSet('release', 'profile')][string]$Configuration = 'release',
    [Parameter(Mandatory)][string]$O3de,
    [Parameter(Mandatory)][string]$O3deBuild,
    [Parameter(Mandatory)][string]$Output # The DLL has to be next to O3DE's own DLLs.
)
$ErrorActionPreference = 'Stop'

$interface = Join-Path $PSScriptRoot '..\..\servers\rendering\renderer_rd\atom' -Resolve
$generated = "$O3deBuild\o3de" # Headers and packages that the O3DE build creates.
$libraries = "$O3deBuild\lib"

if (-not $env:VSCMD_VER) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Visual Studio with C++ was not found.' }
    # The batch file only changes its own process, so its environment is copied into this one.
    $lines = cmd /c "call `"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set"
    if ($LASTEXITCODE) { throw 'vcvars64.bat failed.' }
    foreach ($line in $lines) {
        $name, $value = $line -split '=', 2
        if ($name) { Set-Item -LiteralPath "env:$name" -Value $value }
    }
}

$includes = @($interface) + @(
    'Gems\Atom\RHI\DX12\Code\Source'
    'Gems\Atom\RHI\DX12\Code\Source\Platform\Windows'
    'Gems\Atom\RHI\DX12\Code\Include'
    'Code\Framework\AzCore'
    'Code\Framework\AzCore\Platform\Windows'
    'Code\Framework\AzCore\Platform\Common'
    'Code\3rdParty\cityhash\Include'
    'Code\Framework\AzFramework'
    'Code\Framework\AzFramework\Platform\Windows'
    'Code\Framework\AzNetworking'
    'Code\Framework\AzNetworking\Platform\Common'
    'Code\Framework\AzNetworking\Platform\Windows'
    'Gems\Atom\RHI\Code\Include'
    'Gems\Atom\RHI\DX12\Code\Include\Platform\Windows'
    'Gems\Atom\RHI\DX12\External\md5'
    'Code\3rdParty\rapidxml\Include'
    'Gems\Atom\RPI\Code\Include'
    'Gems\Atom\Feature\Common\Code\Include'
    'Gems\Atom\Utils\Code\Include'
    'Gems\Atom\Feature\Common\Code\3rdParty\ACES'
).ForEach({ "$O3de\$_" }) + @(
    'Code\Framework\AzNetworking\Azcg\Generated\AzNetworking'
    'Code\3rdParty\lua\Include'
    'Code\3rdParty\rapidjson\Include'
    'Code\3rdParty\zlib\Include'
    'Code\3rdParty\zstd\Include'
    'Code\3rdParty\lz4\Include'
    'Code\3rdParty\xxhash\Include'
    'Code\3rdParty\directx-headers\Include'
    'Code\3rdParty\directx-headers\Include\directx'
    'Code\3rdParty\d3d12-memory-allocator\Include'
    'Gems\Atom\Feature\Common\Code'
).ForEach({ "$generated\$_" })

$options = -split '/nologo /c /MP /std:c++20 /MD /O2 /EHsc /bigobj /permissive- /Zc:preprocessor /Zc:__cplusplus /Zc:lambda
    /W3 /wd4201 /wd4324 /wd4251 /wd4275 /wd4910 /wd4244 /wd4267
    /D_HAS_EXCEPTIONS=0 /DNDEBUG /D_ENABLE_EXTENDED_ALIGNED_STORAGE /D_SILENCE_STDEXT_ARR_ITERS_DEPRECATION_WARNING
    /D_WIN32 /DWIN32 /D_WIN64 /DWIN64 /DNOMINMAX /DD3D12MA_USING_DIRECTX_HEADERS'

# These have to match the O3DE build, because they change the layout of O3DE's classes.
$configurationOptions = @{
    release = -split '/D_RELEASE /DRELEASE /DAZ_RELEASE_BUILD'
    profile = -split '/D_PROFILE /DAZ_PROFILE_BUILD /DAZ_ENABLE_TRACING /DAZ_ENABLE_DEBUG_TOOLS'
}

$linkLibraries = -split 'AzCore.lib AzFramework.lib AzNetworking.lib Atom_RHI.Public.lib Atom_RHI.Reflect.lib Atom_RPI.Public.lib
    Atom_Feature_Common.Public.lib Atom_Utils.Static.lib Atom_RHI_DX12.Reflect.lib Atom_RHI_DX12.Private.Static.lib
    d3d12-memory-allocator.lib directx-headers.lib OpenSSL_md5.lib
    d3d12.lib dxgi.lib dxguid.lib version.lib user32.lib advapi32.lib'

$objects = "$Output\obj\$Configuration"
New-Item -ItemType Directory -Force $Output, $objects | Out-Null

# Response files, because the command line would be too long.
$options + $configurationOptions[$Configuration] + "/DAZ_BUILD_CONFIGURATION_TYPE=\`"$Configuration\`"" +
    "/DCMAKE_INTDIR=\`"$Configuration\`"" + $includes.ForEach({ "/I`"$_`"" }) + "/Fo`"$objects\\`"" +
    "`"$PSScriptRoot\speed_atom_probe_v2.cpp`"" + "`"$PSScriptRoot\speed_atom_scene_host.cpp`"" |
    Set-Content -Encoding Unicode "$objects\compile.rsp"
cl "@$objects\compile.rsp"
if ($LASTEXITCODE) { throw 'Compiling the Atom library failed.' }

@('/nologo', '/DLL', '/MACHINE:X64', "/OUT:`"$Output\speed_atom_probe.dll`"", "/IMPLIB:`"$objects\speed_atom_probe.lib`"",
    "/LIBPATH:`"$libraries\$Configuration`"", "`"$objects\speed_atom_probe_v2.obj`"", "`"$objects\speed_atom_scene_host.obj`"") +
    $linkLibraries | Set-Content -Encoding Unicode "$objects\link.rsp"
link "@$objects\link.rsp"
if ($LASTEXITCODE) { throw 'Linking the Atom library failed.' }

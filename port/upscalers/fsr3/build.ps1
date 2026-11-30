param(
    [ValidateSet("linux", "windows")]
    [string]$Target = "linux",
    [string]$Tools = "E:\tools",
    [string]$Out = ""
)
$ErrorActionPreference = "Stop"

$here = $PSScriptRoot
$port = Split-Path (Split-Path $here -Parent) -Parent
$work = Join-Path $port "build-fsr3"
$sdk = Join-Path $work "sdk"
$tag = "v1.1.4"
$commit = "c6efa6bf7f2027b3ec94f28578bb5965eabb9e55"
$sparse = @("/LICENSE.txt", "/ffx-api/", "/sdk/include/", "/sdk/src/backends/vk/", "/sdk/src/backends/shared/", "/sdk/src/components/fsr3upscaler/",
            "/sdk/src/shared/", "/sdk/tools/binary_store/")

function Invoke-Native([string]$exe, [string[]]$arguments) {
    & $exe @arguments
    if ($LASTEXITCODE) { throw "$exe failed ($LASTEXITCODE)" }
}

New-Item -ItemType Directory -Force $work | Out-Null
if (-not (Test-Path (Join-Path $sdk ".git"))) {
    Invoke-Native git @("clone", "-q", "--filter=blob:none", "--no-checkout", "--branch", $tag, "https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK", $sdk)
    Invoke-Native git (@("-C", $sdk, "sparse-checkout", "set", "--no-cone") + $sparse)
}
Invoke-Native git @("-C", $sdk, "checkout", "-q", "--force", $commit)
Invoke-Native git @("-C", $sdk, "clean", "-q", "-fdx")
if ((git -C $sdk rev-parse HEAD) -ne $commit) { throw "FidelityFX SDK is not at $commit" }
Invoke-Native git @("-C", $sdk, "apply", (Join-Path $here "fsr3.patch"))

$gpu = Join-Path $sdk "sdk\include\FidelityFX\gpu"
$shaders = Join-Path $work "shaders"
if (Test-Path $shaders) { Remove-Item -Recurse -Force $shaders }
New-Item -ItemType Directory -Force $shaders | Out-Null
$compiler = Join-Path $sdk "sdk\tools\binary_store\FidelityFX_SC.exe"
$base = @("-reflection", "-deps=gcc", "-DFFX_GPU=1",
          "-DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0", "-DFFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0",
          "-DFFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1", "-DFFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0",
          "-DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2",
          "-compiler=glslang", "-e", "CS", "--target-env", "vulkan1.2", "-S", "comp", "-Os", "-DFFX_GLSL=1",
          "-DFFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE={0,1}", "-DFFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT={0,1}",
          "-DFFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS={0,1}", "-DFFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS={0,1}",
          "-DFFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH={0,1}", "-DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING={0,1}",
          "-I$gpu", "-I$gpu\fsr3upscaler", "-output=$shaders")
$variants = @(@("", "0"), @("_wave64", "0"), @("_16bit", "1"), @("_wave64_16bit", "1"))
Push-Location $work
try {
    foreach ($pass in Get-ChildItem (Join-Path $sdk "sdk\src\backends\vk\shaders\fsr3upscaler") -Filter *.glsl) {
        foreach ($v in $variants) {
            & $compiler @base "-name=$($pass.BaseName)$($v[0])" "-DFFX_HALF=$($v[1])" $pass.FullName | Out-Null
            if ($LASTEXITCODE) { throw "FidelityFX_SC failed on $($pass.Name)$($v[0])" }
        }
    }
} finally { Pop-Location }

$bin = (Join-Path $Tools "llvm-mingw\bin") -replace '\\', '/'
if ($Target -eq "linux") {
    $sysroot = (Join-Path $Tools "linux-sysroot") -replace '\\', '/'
    $toolchain = @("-DCMAKE_TOOLCHAIN_FILE=$port\linux.cmake", "-DASURA_LLVM_BIN=$bin", "-DASURA_SYSROOT=$sysroot")
    $vulkan = Join-Path $port "build-linux\vcpkg_installed\x64-linux-llvm\include"
    $lib = "amd_fidelityfx_fsr3_vk.so"
    if (-not $Out) { $Out = Join-Path $port "upscalers\linux" }
} else {
    $toolchain = @("-DCMAKE_C_COMPILER=$bin/x86_64-w64-mingw32-clang.exe", "-DCMAKE_CXX_COMPILER=$bin/x86_64-w64-mingw32-clang++.exe")
    $vulkan = Join-Path $port "build\vcpkg_installed\x64-llvm-mingw\include"
    $lib = "amd_fidelityfx_fsr3_vk.dll"
    if (-not $Out) { $Out = Join-Path $work "windows" }
}
$build = Join-Path $work "build-$Target"
Invoke-Native cmake (@("-S", $here, "-B", $build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release") + $toolchain +
                     @("-DFFX_SDK_DIR=$($sdk -replace '\\','/')", "-DFFX_SHADER_DIR=$($shaders -replace '\\','/')", "-DFFX_VULKAN_INCLUDE=$($vulkan -replace '\\','/')"))
Invoke-Native cmake @("--build", $build)
New-Item -ItemType Directory -Force $Out | Out-Null
Copy-Item (Join-Path $build $lib) (Join-Path $Out $lib) -Force
Copy-Item (Join-Path $sdk "LICENSE.txt") (Join-Path $Out "LICENSE-FidelityFX.txt") -Force
"built $(Join-Path $Out $lib)"

param(
    [switch]$Install,
    [string]$ModsDir = $env:GTA6_MODS_DIR
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$mingw = "C:\msys64\mingw64\bin"
$gpp = Join-Path $mingw "g++.exe"

if (-not (Test-Path $gpp)) {
    throw "MSYS2 mingw64 g++ not found at $gpp"
}

$env:PATH = "$mingw;$env:PATH"
$build = Join-Path $root "build"
New-Item -ItemType Directory -Force -Path $build | Out-Null

$coreSources = @(
    "src\seh_guard.cpp",
    "src\script_dispatch.cpp",
    "src\input_blocker.cpp",
    "src\wallet.cpp",
    "src\vehicles.cpp",
    "src\player.cpp",
    "src\weather.cpp",
    "src\weapons.cpp",
    "src\menu_overlay.cpp"
) | ForEach-Object { Join-Path $root $_ }

$dllMain = Join-Path $root "src\dllmain.cpp"
$outAsi = Join-Path $build "gta6_mod_menu.asi"

Write-Host "[1/2] Building gta6_mod_menu.asi (x86_64, C++20, -O3, static runtime)..."
& $gpp -std=c++20 -O3 -Wall -Wextra -Wno-missing-field-initializers -Wno-cast-function-type `
    -ffunction-sections -fdata-sections -shared -s `
    -static -static-libgcc -static-libstdc++ "-Wl,--gc-sections" `
    $coreSources $dllMain `
    -lpsapi -lgdiplus -lgdi32 -luser32 `
    -o $outAsi
if ($LASTEXITCODE -ne 0) { throw "Failed to build gta6_mod_menu.asi" }

$sizeKB = [math]::Round((Get-Item $outAsi).Length / 1024, 1)
Write-Host "Built: $outAsi ($sizeKB KB)"

Write-Host "[2/2] Building & running unit tests..."
$testExe = Join-Path $build "test_mod_menu.exe"
$testSrc = Join-Path $root "tests\test_mod_menu.cpp"
& $gpp -std=c++20 -O2 -Wall -Wextra -Wno-missing-field-initializers -Wno-cast-function-type `
    -static -static-libgcc -static-libstdc++ `
    (Join-Path $root "src\seh_guard.cpp") (Join-Path $root "src\script_dispatch.cpp") (Join-Path $root "src\input_blocker.cpp") `
    (Join-Path $root "src\wallet.cpp") (Join-Path $root "src\vehicles.cpp") (Join-Path $root "src\player.cpp") `
    (Join-Path $root "src\weather.cpp") (Join-Path $root "src\weapons.cpp") $testSrc `
    -lpsapi -luser32 `
    -o $testExe
if ($LASTEXITCODE -ne 0) { throw "Failed to build test_mod_menu.exe" }
& $testExe
if ($LASTEXITCODE -ne 0) { throw "Unit tests failed" }

if ($Install) {
    if (-not $ModsDir) { throw "Specify -ModsDir <path-to-launcher-mods> or set GTA6_MODS_DIR" }
    if (-not (Test-Path -LiteralPath $ModsDir)) { throw "Mods directory not found at $ModsDir" }

    $oldMoneyAsi = Join-Path $ModsDir "money_mod.asi"
    if (Test-Path -LiteralPath $oldMoneyAsi) {
        $bakPath = Join-Path $ModsDir "money_mod.asi.disabled"
        Move-Item -LiteralPath $oldMoneyAsi -Destination $bakPath -Force
        Write-Host "Disabled legacy standalone plugin: money_mod.asi -> money_mod.asi.disabled"
    }

    Copy-Item -LiteralPath $outAsi -Destination (Join-Path $ModsDir "gta6_mod_menu.asi") -Force
    Write-Host "Installed: $(Join-Path $ModsDir 'gta6_mod_menu.asi')"
}

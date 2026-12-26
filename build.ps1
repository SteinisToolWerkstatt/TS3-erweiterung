param(
    [Parameter(Mandatory)][string]$Sdk,
    [Parameter(Mandatory)][string]$Compiler,
    [Parameter(Mandatory)][string]$WorldSource,
    [Parameter(Mandatory)][string]$SqliteSource,
    [Parameter(Mandatory)][string]$PluginDirectory,
    [switch]$Test
)
# SDK is the root of TeamSpeak's SDK tag 26. Compiler is the full path to
# x86_64-w64-mingw32-g++.exe from llvm-mingw 20250613 (UCRT).
# For the test, extract the .ts3_plugin package first and use its plugins folder.
$ErrorActionPreference = 'Stop'
$include = Join-Path (Resolve-Path $Sdk) 'include'
$output = New-Item -ItemType Directory -Force $PluginDirectory
$dll = Join-Path $output.FullName 'kanalansage_win64.dll'
$sqlite = (Resolve-Path $SqliteSource).Path
$support = New-Item -ItemType Directory -Force (Join-Path $output.FullName 'kanalansage')
$helper = Join-Path $support.FullName 'meldungen.exe'
$cCompiler = Join-Path (Split-Path -Parent $Compiler) 'x86_64-w64-mingw32-gcc.exe'
$flags = @('-std=c++17', '-static', '-O2', '-Wall', '-Wextra', "-I$include")
$worldSrc = Join-Path (Resolve-Path $WorldSource) 'src'
$worldUnits = @('dio','stonemask','cheaptrick','d4c','synthesis','common','matlabfunctions','fft') |
    ForEach-Object { Join-Path $worldSrc "$_.cpp" }
$windres = Join-Path (Split-Path -Parent $Compiler) 'x86_64-w64-mingw32-windres.exe'
$resource = Join-Path ([System.IO.Path]::GetTempPath()) ('TS3-Dialog-' + [guid]::NewGuid() + '.o')
$sqliteObject = Join-Path ([System.IO.Path]::GetTempPath()) ('TS3-SQLite-' + [guid]::NewGuid() + '.o')
try {
    & $cCompiler -O2 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DQS=0 -c (Join-Path $sqlite 'sqlite3.c') -o $sqliteObject
    if ($LASTEXITCODE) { throw 'SQLite-Build fehlgeschlagen.' }
    & $Compiler @flags "-I$sqlite" -municode -s (Join-Path $PSScriptRoot 'src\meldungen_helper.cpp') $sqliteObject -o $helper
    if ($LASTEXITCODE) { throw 'Meldungshelfer-Build fehlgeschlagen.' }
    & $windres -c 65001 -i (Join-Path $PSScriptRoot 'src\dialog.rc') -o $resource -O coff
    if ($LASTEXITCODE) { throw 'Dialog-Build fehlgeschlagen.' }
    & $Compiler @flags "-I$worldSrc" "-I$sqlite" -shared -s (Join-Path $PSScriptRoot 'src\kanalansage.cpp') (Join-Path $PSScriptRoot 'src\voice_variant.cpp') @worldUnits $sqliteObject $resource -o $dll -lole32 -luser32 -lgdi32 -lcomdlg32 -ldwmapi -luxtheme
    if ($LASTEXITCODE) { throw 'Plugin-Build fehlgeschlagen.' }
} finally {
    if (Test-Path -LiteralPath $resource) { Remove-Item -LiteralPath $resource }
    if (Test-Path -LiteralPath $sqliteObject) { Remove-Item -LiteralPath $sqliteObject }
}
if ($Test) {
    $scratch = Join-Path ([System.IO.Path]::GetTempPath()) ('TS3-Sprachtest-' + [guid]::NewGuid())
    New-Item -ItemType Directory $scratch | Out-Null
    $testExe = Join-Path $scratch 'smoke.exe'
    & $Compiler @flags (Join-Path $PSScriptRoot 'tests\smoke.cpp') -o $testExe -luser32
    if ($LASTEXITCODE) { throw 'Test-Build fehlgeschlagen.' }
    & python (Join-Path $PSScriptRoot 'tests\notifications.py') $helper $testExe $dll $scratch
    if ($LASTEXITCODE) { throw 'Sprachtest fehlgeschlagen.' }
    Write-Output "Testaufnahmen: $scratch"
}

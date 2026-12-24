# .\build.ps1 esp32 build
# .\build.ps1 esp32c5 -p COM8 flash monitor
# Each target has its own build folder and settings, so switching never forces a clean build.
$Target = $args[0]
[string[]]$IdfArgs = $args | Select-Object -Skip 1
if ($Target -notin 'esp32','esp32c5') { throw 'First argument must be esp32 or esp32c5.' }
if (-not $IdfArgs) { $IdfArgs = @('build') }
$idf = if ($env:TM_IDF_PATH) { $env:TM_IDF_PATH } else { 'C:\esp\v5.5.6\esp-idf' }
if (-not (Test-Path "$idf\export.ps1")) { throw "ESP-IDF not found at $idf. Set TM_IDF_PATH." }
. "$idf\export.ps1" | Out-Null
if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) { throw 'ESP-IDF did not start. Run this from PowerShell, not Git Bash.' }
Push-Location $PSScriptRoot
try {
    idf.py -B "build/$Target" -D "IDF_TARGET=$Target" -D "SDKCONFIG=build/$Target/sdkconfig" @IdfArgs
    $code = $LASTEXITCODE
} finally { Pop-Location }
exit $code

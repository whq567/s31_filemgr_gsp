param(
    [switch]$Full,
    [switch]$Preview,
    [string]$Port = 'COM3',
    [ValidateRange(115200,3000000)][int]$Baud = 921600,
    [string]$Python = 'E:/Espressif/tools/python/v6.1.1/venv/Scripts/python.exe'
)
$ErrorActionPreference = 'Stop'
$image = Join-Path $PSScriptRoot '../build/esp32s3-idf5_co5300-qspi_lvgl8.bin'
if (!(Test-Path -LiteralPath $image -PathType Leaf)) { throw 'Build the application first.' }
$env:PYTHONUTF8 = '1'
$baseline = Join-Path $PSScriptRoot '../build/last_verified_app.bin'
$extra = @()
if (!$Full -and (Test-Path -LiteralPath $baseline -PathType Leaf)) {
    # Keep full-image verification enabled, including unchanged sectors.
    $extra = @('--diff-with', $baseline)
}
$flashArgs = @('-u','-m','esptool','--chip','esp32s31','-p',$Port,'-b',$Baud,
               '--before','usb-reset','--after','hard-reset','write-flash',
               '--flash-mode','dio','--flash-freq','80m','--flash-size','16MB','0x10000',$image) + $extra
if ($Preview) { Write-Output ($flashArgs -join ' '); return }
$hash = (Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash
& $Python @flashArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
if ((Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash -ne $hash) {
    throw 'Image changed during flashing. Baseline not updated.'
}
Copy-Item -LiteralPath $image -Destination $baseline -Force
exit 0

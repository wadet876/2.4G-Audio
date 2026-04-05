param(
  [Parameter(Mandatory = $true)]
  [string]$Port,

  [string]$Baud = "921600"
)

$repoRoot = Split-Path -Parent $PSScriptRoot
$dataDir = Join-Path $repoRoot "CS3651_TX\data"
$imagePath = Join-Path $env:TEMP "cs3651_tx_littlefs.bin"

$mklittlefs = "C:\Users\Wadet\AppData\Local\Arduino15\packages\esp32\tools\mklittlefs\4.0.2-db0513a\mklittlefs.exe"
$esptool = "C:\Users\Wadet\AppData\Local\Arduino15\packages\esp32\tools\esptool_py\5.1.0\esptool.exe"

# Matches ESP32S3 "No OTA (2MB APP/2MB SPIFFS)".
# LittleFS uses the same data partition offset and size on this board layout.

if (-not (Test-Path $dataDir)) {
  throw "Data directory not found: $dataDir"
}

if (-not (Test-Path $mklittlefs)) {
  throw "mklittlefs not found: $mklittlefs"
}

if (-not (Test-Path $esptool)) {
  throw "esptool not found: $esptool"
}

& $mklittlefs -c $dataDir -b 4096 -p 256 -s 0x1E0000 $imagePath
if ($LASTEXITCODE -ne 0) {
  throw "Failed to build LittleFS image."
}

& $esptool --chip esp32s3 --port $Port --baud $Baud write_flash 0x210000 $imagePath
if ($LASTEXITCODE -ne 0) {
  throw "Failed to upload LittleFS image."
}

Write-Host "LittleFS upload complete: $imagePath -> $Port"

<#
.SYNOPSIS
  One-command installer for NodeMCU WiFi Repeater (ESP8266EX).
.EXAMPLE
  irm https://raw.githubusercontent.com/ekceorajnish/nodemcu-repeater/main/install.ps1 | iex
#>
param(
  [string]$Port = "",
  [int]$Baud = 460800
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$Repo = "ekceorajnish/nodemcu-repeater"
$WorkDir = Join-Path $env:LOCALAPPDATA "nodemcu-repeater-installer"
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

function Write-Step([string]$Msg) { Write-Host "`n==> $Msg" -ForegroundColor Cyan }
function Write-Ok([string]$Msg)   { Write-Host "    [OK] $Msg" -ForegroundColor Green }
function Write-Warn([string]$Msg) { Write-Host "    [!] $Msg" -ForegroundColor Yellow }
function Download-Fast([string]$Url, [string]$OutFile) {
  $curl = Get-Command curl.exe -ErrorAction SilentlyContinue
  if ($curl) {
    & $curl.Source -fL --silent --show-error $Url -o $OutFile
    if ($LASTEXITCODE -eq 0 -and (Test-Path $OutFile) -and (Get-Item $OutFile).Length -gt 0) { return }
  }
  $wc = New-Object System.Net.WebClient
  $wc.Headers.Add("User-Agent", "NodeMCU-Repeater-Installer")
  $wc.DownloadFile($Url, $OutFile)
}

Write-Host ""
Write-Host "=====================================================" -ForegroundColor Blue
Write-Host "   NodeMCU WiFi Repeater - One-Command Installer" -ForegroundColor White
Write-Host "   https://github.com/$Repo" -ForegroundColor DarkGray
Write-Host "=====================================================" -ForegroundColor Blue

# 1. Detect NodeMCU Serial COM Port
Write-Step "Detecting NodeMCU USB port (USB port check kar rahe hain)..."
if (-not $Port) {
  $usbPorts = Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match '\(COM\d+\)' -and $_.Name -match 'CP210|CH340|CH341|CH9102|FTDI|USB.*Serial|UART' } |
    ForEach-Object {
      if ($_.Name -match '\((COM\d+)\)') {
        [PSCustomObject]@{ Port = $matches[1]; Name = $_.Name }
      }
    }

  if (-not $usbPorts) {
    $rawPorts = [System.IO.Ports.SerialPort]::GetPortNames() | Sort-Object -Unique
    $usbPorts = $rawPorts | ForEach-Object { [PSCustomObject]@{ Port = $_; Name = "Serial Port ($_)" } }
  }

  $usbPorts = @($usbPorts)
  if ($usbPorts.Count -eq 0) {
    Write-Host ""
    Write-Host "ERROR: No NodeMCU USB port found!" -ForegroundColor Red
    Write-Host "Hindi Help:" -ForegroundColor Yellow
    Write-Host "  1. Check karein ki aapki USB cable 'Data Cable' hai (sirf charging cable nahi)."
    Write-Host "  2. NodeMCU ko dusre USB port mein lagayein."
    Write-Host "  3. Agar driver missing hai to CP210x ya CH340 USB driver install karein."
    throw "No serial COM port detected."
  } elseif ($usbPorts.Count -eq 1) {
    $Port = $usbPorts[0].Port
    Write-Ok "Found $($usbPorts[0].Name)"
  } else {
    Write-Host "Multiple serial ports detected:"
    for ($i = 0; $i -lt $usbPorts.Count; $i++) {
      Write-Host "  [$($i + 1)] $($usbPorts[$i].Port) - $($usbPorts[$i].Name)"
    }
    $choice = Read-Host "Enter number (1-$($usbPorts.Count))"
    $idx = [int]$choice - 1
    if ($idx -lt 0 -or $idx -ge $usbPorts.Count) { throw "Invalid port selection." }
    $Port = $usbPorts[$idx].Port
    Write-Ok "Selected $Port"
  }
}

# 2. Resolve Official Release Firmware Binary + SHA256
Write-Step "Fetching latest NodeMCU Repeater release firmware..."
$headers = @{ "User-Agent" = "NodeMCU-Repeater-Installer" }
$fwPath = Join-Path $WorkDir "nodemcu-repeater-firmware.bin"
$sumUrl = ""

try {
  $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers $headers
  $binAsset = $rel.assets | Where-Object { $_.name -like "*.bin" } | Select-Object -First 1
  $sumAsset = $rel.assets | Where-Object { $_.name -eq "SHA256SUMS.txt" } | Select-Object -First 1
  if (-not $binAsset) { throw "No .bin asset in latest release." }
  $fwUrl = $binAsset.browser_download_url
  $fwName = $binAsset.name
  if ($sumAsset) { $sumUrl = $sumAsset.browser_download_url }
  Write-Ok "Release $($rel.tag_name): $fwName"
} catch {
  $fwName = "nodemcu-repeater-v1.0.0.bin"
  $fwUrl = "https://github.com/$Repo/releases/download/v1.0.0/$fwName"
  $sumUrl = "https://github.com/$Repo/releases/download/v1.0.0/SHA256SUMS.txt"
  Write-Warn "Using fallback v1.0.0 release URL"
}

Download-Fast $fwUrl $fwPath
if ($sumUrl) {
  $sumPath = Join-Path $WorkDir "SHA256SUMS.txt"
  try {
    Download-Fast $sumUrl $sumPath
    $expectedLine = Get-Content $sumPath | Where-Object { $_ -match [regex]::Escape($fwName) } | Select-Object -First 1
    if ($expectedLine -match '([a-fA-F0-9]{64})') {
      $expectedHash = $matches[1].ToLower()
      $actualHash = (Get-FileHash $fwPath -Algorithm SHA256).Hash.ToLower()
      if ($actualHash -ne $expectedHash) {
        throw "SHA256 mismatch! Expected $expectedHash, got $actualHash"
      }
      Write-Ok "SHA256 verified ($($actualHash.Substring(0,12))...)"
    }
  } catch {
    if ($_.Exception.Message -match "SHA256 mismatch") { throw }
    Write-Warn "Skipping checksum verification (SHA256SUMS.txt unavailable)"
  }
}

# 3. Ensure Standalone esptool.exe
Write-Step "Preparing esptool flasher..."
$esptool = Get-ChildItem -Path $WorkDir -Filter "esptool.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
if (-not $esptool) {
  $cmdTool = Get-Command esptool -ErrorAction SilentlyContinue
  if ($cmdTool) { $esptool = $cmdTool.Source }
}

if (-not $esptool) {
  $espUrl = "https://github.com/espressif/esptool/releases/download/v5.7.0/esptool-v5.7.0-windows-amd64.zip"
  try {
    $espRel = Invoke-RestMethod -Uri "https://api.github.com/repos/espressif/esptool/releases/latest" -Headers $headers
    $winAsset = $espRel.assets | Where-Object { $_.name -match "windows-amd64\.zip$" } | Select-Object -First 1
    if ($winAsset) { $espUrl = $winAsset.browser_download_url }
  } catch {}
  $espZip = Join-Path $WorkDir "esptool.zip"
  $espDir = Join-Path $WorkDir "esptool-bin"
  if (Test-Path $espDir) { Remove-Item $espDir -Recurse -Force }
  Write-Host "    Downloading official Espressif esptool (~65 MB, first time only)..."
  Download-Fast $espUrl $espZip
  Expand-Archive -Path $espZip -DestinationPath $espDir -Force
  Remove-Item $espZip -Force -ErrorAction SilentlyContinue
  $esptool = Get-ChildItem -Path $espDir -Filter "esptool.exe" -Recurse | Select-Object -First 1 -ExpandProperty FullName
  if (-not $esptool) { throw "Failed to extract esptool.exe" }
}
Write-Ok "Using $esptool"

$helpText = (& $esptool --help 2>&1) -join "`n"
$writeCmd = if ($helpText -match "write-flash") { "write-flash" } else { "write_flash" }
$flashIdCmd = if ($helpText -match "flash-id") { "flash-id" } else { "flash_id" }

# 4. Verify ESP8266 Chip
Write-Step "Checking connected board on $Port..."
$chipInfo = (& $esptool --chip auto --port $Port $flashIdCmd 2>&1) -join "`n"
if ($LASTEXITCODE -ne 0) {
  Write-Host $chipInfo -ForegroundColor DarkGray
  throw "Could not talk to board on $Port. Hold FLASH button while plugging USB if needed."
}
if ($chipInfo -notmatch "ESP8266") {
  Write-Host $chipInfo -ForegroundColor DarkGray
  throw "Detected chip on $Port is not an ESP8266."
}
Write-Ok "ESP8266 detected on $Port"

# 5. Flash Firmware
Write-Step "Flashing NodeMCU WiFi Repeater to $Port (kuch seconds rukhein)..."
& $esptool --chip esp8266 --port $Port --baud $Baud $writeCmd -z --flash-mode dio --flash-freq 40m --flash-size detect 0x00000 $fwPath
if ($LASTEXITCODE -ne 0 -and $Baud -ne 115200) {
  Write-Warn "Retrying at safe 115200 baud..."
  & $esptool --chip esp8266 --port $Port --baud 115200 $writeCmd -z --flash-mode dio --flash-freq 40m --flash-size detect 0x00000 $fwPath
}
if ($LASTEXITCODE -ne 0) { throw "Flashing failed on $Port." }

Write-Host ""
Write-Host "=====================================================" -ForegroundColor Green
Write-Host "   SUCCESS! NodeMCU WiFi Repeater Installed!" -ForegroundColor Green
Write-Host "=====================================================" -ForegroundColor Green
Write-Host "  1. Phone/Laptop Wi-Fi mein connect karein:" -ForegroundColor White
Write-Host "     SSID: NodeMCU-Repeater" -ForegroundColor Cyan
Write-Host "     Pass: 12345678" -ForegroundColor Cyan
Write-Host "  2. Browser mein kholein:" -ForegroundColor White
Write-Host "     http://192.168.4.1  ya  http://repeater.local" -ForegroundColor Cyan
Write-Host "  3. WiFi tab -> Apna 2.4 GHz Wi-Fi chunein -> Connect!" -ForegroundColor White
Write-Host "=====================================================" -ForegroundColor Green

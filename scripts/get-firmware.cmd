@echo off
setlocal
REM SPDX-License-Identifier: GPL-3.0-or-later
REM Standalone downloader for Microsoft Xbox Wireless Adapter firmware
REM (from Jacckii/Xbox360-Series-Controllers-Native get-firmware.ps1).
REM Saves xone_dongle_02fe.bin and xone_dongle_02e6.bin directly next to this
REM script AND into Apps\xadapter\ using official Microsoft Update CABs.

powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference = 'Stop';" ^
  "$outDir = '%~dp0'.TrimEnd('\');" ^
  "$appsDir = Join-Path $outDir 'Apps\xadapter';" ^
  "$firmware = @(" ^
  "  @{ name='xone_dongle_02fe.bin'; adapter='slim adapter (045e:02fe)'; file='FW_ACC_00U.bin'; hash='48084D9FA53B9BB04358F3BB127B7495DC8F7BB0B3CA1437BD24EF2B6EABDF66'; url='https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2017/07/1cd6a87c-623f-4407-a52d-c31be49e925c_e19f60808bdcbfbd3c3df6be3e71ffc52e43261e.cab' }," ^
  "  @{ name='xone_dongle_02e6.bin'; adapter='original adapter (045e:02e6)'; file='FW_ACC_00U.bin'; hash='080CE4091E53A4EF3E5FE29939F51FD91F46D6A88BE6D67EB6E99A5723B3A223'; url='https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2017/03/2ea9591b-f751-442c-80ce-8f4692cdc67b_6b555a3a288153cf04aec6e03cba360afe2fce34.cab' }" ^
  ");" ^
  "$tmp = Join-Path ([IO.Path]::GetTempPath()) ('xadapter-' + [guid]::NewGuid());" ^
  "New-Item -ItemType Directory -Force -Path $tmp, $appsDir | Out-Null;" ^
  "try {" ^
  "  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12;" ^
  "  foreach ($fw in $firmware) {" ^
  "    Write-Host ('Downloading ' + $fw.adapter + ' firmware from Microsoft...');" ^
  "    $cab = Join-Path $tmp ($fw.name + '.cab');" ^
  "    $ext = Join-Path $tmp $fw.name;" ^
  "    New-Item -ItemType Directory -Force -Path $ext | Out-Null;" ^
  "    Invoke-WebRequest -Uri $fw.url -OutFile $cab -UseBasicParsing;" ^
  "    & \"$env:SystemRoot\System32\tar.exe\" -xf $cab -C $ext $fw.file;" ^
  "    if ($LASTEXITCODE -ne 0) { throw ('Failed to extract ' + $fw.file) };" ^
  "    $binPath = Join-Path $ext $fw.file;" ^
  "    $got = (Get-FileHash $binPath -Algorithm SHA256).Hash;" ^
  "    if ($got -ne $fw.hash) { throw ('SHA-256 mismatch: ' + $got) };" ^
  "    Copy-Item -Force $binPath (Join-Path $outDir $fw.name);" ^
  "    Copy-Item -Force $binPath (Join-Path $appsDir $fw.name);" ^
  "    Write-Host ('Saved ' + (Join-Path $outDir $fw.name)) -ForegroundColor Green;" ^
  "  }" ^
  "} finally { Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue }"
if errorlevel 1 (
  echo.
  echo Download failed. Check your Internet connection and try again.
  pause
  exit /b 1
)
echo.
echo Done! Copy the .bin files next to USB_MULTI_HUB_X360.xex (or copy the Apps folder) to your console.
pause

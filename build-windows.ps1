$ErrorActionPreference = 'Stop'

$output = Join-Path $PSScriptRoot 'dist'
New-Item -ItemType Directory -Path $output -Force | Out-Null

& g++ -std=c++17 -O2 -Wall -Wextra -pedantic `
  (Join-Path $PSScriptRoot 'desktop/src/main.cpp') `
  -o (Join-Path $output 'savebridge-server.exe') `
  -lws2_32
if ($LASTEXITCODE -ne 0) { throw 'Could not build savebridge-server.exe.' }

& g++ -std=c++17 -O2 -Wall -Wextra -pedantic -mwindows `
  (Join-Path $PSScriptRoot 'desktop/src/gui.cpp') `
  -o (Join-Path $output 'savebridge-gui.exe') `
  -lcomctl32 -lole32 -lshell32 -lws2_32
if ($LASTEXITCODE -ne 0) { throw 'Could not build savebridge-gui.exe.' }

Write-Host "Built SaveBridge in $output"

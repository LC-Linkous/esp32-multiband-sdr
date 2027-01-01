# SPDX-License-Identifier: GPL-3.0-only
#
# Test the ready-made Windows package, after windows\setup.bat. No board needed:
#
#	powershell -ExecutionPolicy Bypass -File tests\windows.ps1

$ErrorActionPreference = 'Stop'
$dir = Join-Path (Split-Path $PSScriptRoot) 'windows'
$port = 28073
$script:bad = 0

function Check($what, $ok, $detail) {
	if ($ok) {
		Write-Host "ok   $what"
		return
	}
	Write-Host "FAIL $what"
	Write-Host ($detail | Out-String)
	$script:bad++
}

# Run a command in cmd, with its errors. Windows PowerShell would treat text on
# stderr as a failure of its own.
function Run($command) {
	Push-Location $dir
	try {
		$text = & cmd /c "$command 2>&1" | Out-String
	} finally {
		Pop-Location
	}
	return @{ Text = $text; Status = $LASTEXITCODE }
}

foreach ($name in 'sdr.exe', 'esptool.exe', 'index.html', 'bands.js') {
	if (-not (Test-Path (Join-Path $dir $name))) {
		Write-Host "$name is missing, first run windows\setup.bat"
		exit 1
	}
}

$r = Run 'sdr.exe --test'
Check 'self-tests' ($r.Status -eq 0 -and $r.Text -match 'all passed') $r.Text

$firmware = @(Get-ChildItem $dir -Filter 'esp32-multiband-sdr-*.bin')
Check 'three firmware files' ($firmware.Count -eq 3) $firmware
foreach ($file in $firmware) {
	$r = Run "esptool.exe --chip esp32c6 image-info $($file.Name)"
	Check "flash tool reads $($file.Name)" ($r.Status -eq 0 -and
		$r.Text -match 'ESP32-C6 Image Header') $r.Text
}

# The command that lists the ports, alone: the script around it waits for keys.
$line = Get-Content (Join-Path $dir 'flash-board.bat') |
	Where-Object { $_ -match '^powershell ' }
$list = Join-Path $dir 'list-ports.bat'
Set-Content $list "@echo off`r`n$line" -Encoding Ascii
$r = Run 'list-ports.bat'
Remove-Item $list
Check 'list of the ports' ($r.Status -eq 0 -and $line -and
	$r.Text -notmatch 'CategoryInfo|Exception') $r.Text
Write-Host "     ports of this computer: $($r.Text.Trim())"

$r = Run 'flash-board.bat foo 1'
Check 'flash-board.bat: not a port' ($r.Status -ne 0 -and
	$r.Text -match 'is not a port') $r.Text
$r = Run 'flash-board.bat COM250 4'
Check 'flash-board.bat: not a board' ($r.Status -ne 0 -and
	$r.Text -match 'is not a board') $r.Text
$names = @{ 1 = 'sdr-esp32c6-v'; 2 = 'xiao-esp32c6-v'; 3 = 'external-antenna-v' }
foreach ($board in 1, 2, 3) {
	$r = Run "flash-board.bat COM250 $board"
	Check "flash-board.bat: port without a board, type $board" ($r.Status -ne 0 -and
		$r.Text -match "Writing esp32-multiband-.*$($names[$board])" -and
		$r.Text -match 'Flashing failed') $r.Text
}

# The program and its page
$log = Join-Path ([IO.Path]::GetTempPath()) 'run-sdr.txt'
$options = @{
	FilePath = 'cmd.exe'
	ArgumentList = "/c run-sdr.bat -P $port -T $($port + 1)"
	WorkingDirectory = $dir
	RedirectStandardError = $log
	PassThru = $true
}
$process = Start-Process @options
$url = "http://127.0.0.1:$port"
$state = $null
try {
	for ($i = 0; $i -lt 30 -and -not $state; $i++) {
		Start-Sleep 1
		try {
			$state = Invoke-RestMethod "$url/state" -TimeoutSec 5
		} catch {
			$state = $null
		}
	}
	$text = Get-Content $log -Raw -ErrorAction SilentlyContinue
	Check 'run-sdr.bat starts the program' ($null -ne $state) $text
	if ($state) {
		$page = Invoke-WebRequest "$url/" -UseBasicParsing -TimeoutSec 5
		$size = (Get-Item (Join-Path $dir 'index.html')).Length
		Check 'page' ($page.RawContentLength -eq $size) `
			"$($page.RawContentLength) bytes, not $size"
		$set = "$url/set?khz=433450&mode=nfm"
		Invoke-WebRequest $set -Method Post -Headers @{ 'X-Sdr' = '1' } `
			-UseBasicParsing -TimeoutSec 5 | Out-Null
		Start-Sleep 2
		$state = Invoke-RestMethod "$url/state" -TimeoutSec 5
		Check 'tune from the page' ($state.khz -eq 433450) $state.khz
	}
} finally {
	# Also ends sdr.exe, which cmd has started.
	& cmd /c "taskkill /T /F /PID $($process.Id) >nul 2>&1"
}

if ($script:bad) {
	Write-Host "$script:bad FAILED"
	exit 1
}
Write-Host 'all passed'
exit 0

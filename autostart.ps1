# Starts Cursor Flick when you log in to Windows (your user's Run key), and starts it now.
#   powershell -ExecutionPolicy Bypass -File autostart.ps1           turn autostart on
#   powershell -ExecutionPolicy Bypass -File autostart.ps1 -Remove   turn it off (and quit it)
param([switch]$Remove)
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$exe = Join-Path $PSScriptRoot 'cursor-flick.exe'

if ($Remove) {
    Remove-ItemProperty -Path $run -Name 'CursorFlick' -ErrorAction SilentlyContinue
    Get-Process cursor-flick -ErrorAction SilentlyContinue | Stop-Process
    # A killed Cursor Flick cannot put the normal cursors back itself, so reset them.
    & $exe --reset
    Write-Host 'Cursor Flick autostart removed.'
    return
}

New-ItemProperty -Path $run -Name 'CursorFlick' -Value "`"$exe`"" -PropertyType String -Force | Out-Null
Write-Host ('Run key: ' + (Get-ItemProperty -Path $run -Name 'CursorFlick').CursorFlick)
if (-not (Get-Process cursor-flick -ErrorAction SilentlyContinue)) { Start-Process $exe }
Start-Sleep -Milliseconds 500
if (Get-Process cursor-flick -ErrorAction SilentlyContinue) { Write-Host 'Cursor Flick is running (see the tray).' }
else { Write-Host 'Cursor Flick did not start: check cursor-flick.log.' }

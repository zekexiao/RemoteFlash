@echo off
rem Stop processes running from this build tree so their locked exes can be replaced.
powershell -NoProfile -Command "$bin='%~dp0build\win-release\bin'; Get-Process -Name remoteflash* -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($bin,[System.StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 300"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cmake --build --preset win-release > build_log.txt 2>&1
if errorlevel 1 exit /b %errorlevel%
ctest --preset win-release >> build_log.txt 2>&1
exit /b %errorlevel%

@echo off
rem Selects the refresh strategy of Colour Label (see README, "Diagnose").
rem   set-refresh-mode.cmd 5      -> use mode 5
rem   set-refresh-mode.cmd reset  -> back to the default
if "%~1"=="" (
  echo Usage: %~nx0 ^<mode^|reset^>
  reg query "HKCU\Software\ColourLabel" /v Refresh 2>nul
  exit /b 1
)
if /i "%~1"=="reset" (
  reg delete "HKCU\Software\ColourLabel" /v Refresh /f
  exit /b 0
)
reg add "HKCU\Software\ColourLabel" /v Refresh /t REG_DWORD /d %~1 /f

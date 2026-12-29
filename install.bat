@echo off
rem Puts the "Desktop 2" icon on your desktop. Optional: install.bat "C:\some\other\folder"
setlocal
set "D2_EXE=%~dp0Desktop2.exe"
set "D2_TO=%~1"
if not exist "%D2_EXE%" (
  echo Desktop2.exe is not here yet. Run build.bat first.
  pause
  exit /b 1
)
powershell -NoProfile -Command "$to = $env:D2_TO; if (-not $to) { $to = [Environment]::GetFolderPath('Desktop') }; $l = (New-Object -ComObject WScript.Shell).CreateShortcut((Join-Path $to 'Desktop 2.lnk')); $l.TargetPath = $env:D2_EXE; $l.WorkingDirectory = Split-Path $env:D2_EXE; $l.IconLocation = $env:D2_EXE + ',0'; $l.Description = 'Open Desktop 2. Drop files here to move them into it.'; $l.Save()" || exit /b 1
echo Done. Double-click "Desktop 2" on your desktop. Keep this folder, the icon needs it.

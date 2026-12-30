@echo off
rem Opens the setup window. Everything it does is in tools\setup.ps1, which you can read.
start "" powershell -NoProfile -ExecutionPolicy Bypass -STA -WindowStyle Hidden -File "%~dp0tools\setup.ps1"

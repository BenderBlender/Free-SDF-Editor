@echo off
chcp 866 >nul
setlocal enabledelayedexpansion
title Voxel Clay - остановка

echo.
echo   Останавливаю сервер Voxel Clay...
echo.

set "FOUND="
for /f "tokens=5" %%p in ('netstat -ano ^| findstr /r /c:"TCP.*:5173 .*LISTENING"') do (
  set "FOUND=1"
  echo   Останавливаю процесс PID %%p
  taskkill /f /pid %%p /t >nul 2>&1
)

if defined FOUND (
  echo.
  echo   Сервер остановлен. Порт 5173 свободен.
) else (
  echo   Сервер не запущен: на порту 5173 никого нет.
)

echo.
ping -n 4 127.0.0.1 >nul 2>&1
exit /b 0

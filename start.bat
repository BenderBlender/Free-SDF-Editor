@echo off
chcp 866 >nul
setlocal
title Voxel Clay - сервер
cd /d "%~dp0voxel-clay"

echo.
echo   Voxel Clay CAD
echo   ------------------------------------------------------
echo   Папка: %CD%
echo.

where node >nul 2>&1
if errorlevel 1 (
  echo   ОШИБКА: Node.js не найден в PATH.
  echo   Установите его с https://nodejs.org и запустите снова.
  echo.
  pause
  exit /b 1
)

if not exist "node_modules" (
  echo   Первый запуск: устанавливаю зависимости, это займёт минуту...
  call npm install
  if errorlevel 1 (
    echo.
    echo   ОШИБКА: npm install не удался, текст ошибки выше.
    pause
    exit /b 1
  )
)

rem Уже запущен? Тогда просто открываем браузер и выходим.
call :port_open
if not errorlevel 1 (
  echo   Сервер уже работает: http://127.0.0.1:5173/
  echo   Открываю браузер.
  start "" "http://127.0.0.1:5173/"
  ping -n 3 127.0.0.1 >nul 2>&1
  exit /b 0
)

echo   Запускаю сервер. Это окно и есть сервер: закрывать его нельзя.
echo   Остановить: Ctrl+C здесь или файл stop.bat.
echo.

rem Браузер откроется сам, как только порт начнёт отвечать.
start "" /b powershell -NoProfile -WindowStyle Hidden -Command "for($i=0;$i -lt 120;$i++){try{$c=New-Object Net.Sockets.TcpClient;$c.Connect('127.0.0.1',5173);$c.Close();Start-Process 'http://127.0.0.1:5173/';break}catch{Start-Sleep -Milliseconds 250}}"

call npm run dev

echo.
echo   Сервер остановлен. Окно можно закрыть.
pause
exit /b 0

:port_open
powershell -NoProfile -Command "try{$c=New-Object Net.Sockets.TcpClient;$c.Connect('127.0.0.1',5173);$c.Close();exit 0}catch{exit 1}"
exit /b %errorlevel%

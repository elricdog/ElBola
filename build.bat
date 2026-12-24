@echo off
rem ElBola build/flash helper. Usage: build.bat [build|flash|monitor|all]
set PATH=C:\Users\Software\AppData\Local\Programs\Python\Python312;C:\Users\Software\AppData\Local\Programs\Python\Python312\Scripts;%PATH%
call C:\esp\v5.3.2\export.bat >nul 2>&1
cd /d "%~dp0"
if "%1"=="flash" (
    idf.py -p COM4 flash
) else if "%1"=="monitor" (
    idf.py -p COM4 monitor
) else if "%1"=="all" (
    idf.py -p COM4 build flash monitor
) else (
    idf.py build
)

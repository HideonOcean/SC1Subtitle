@echo off
rem Rebuild SC1Subtitle.asi (Win32, ASI loader plugin, minhook inlined).
rem Independent of SC1AudioDump. Provenance copied from SC1Dump build_asi.bat.
cd /d "%~dp0"
setlocal
set "MSVC=D:\Software\Microsoft Visual Studio\VC\Tools\MSVC\14.50.35717"
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "MHSRC=D:\Code_GL\SCSC\tool\minhook\src"
set "MHINC=D:\Code_GL\SCSC\tool\minhook\include"
set "OUT=%MSVC%\bin\Hostx86\x86"
set "PATH=%OUT%;%PATH%"

set "INC=/I"%MSVC%\include" /I"%MHINC%" /I"%MHSRC%" /I"%SDK%\Include\10.0.26100.0\ucrt" /I"%SDK%\Include\10.0.26100.0\shared" /I"%SDK%\Include\10.0.26100.0\um""

rem Regenerate subtitle duration table (index.csv -> subtitle_dur.h)
python "..\..\script\audio\gen_subtitle_dur.py"

"%OUT%\cl.exe" /nologo /utf-8 /TC /c /O1 /GF /Gy /MT %INC% "%MHSRC%\buffer.c" "%MHSRC%\hook.c" "%MHSRC%\trampoline.c" "%MHSRC%\hde\hde32.c" "%MHSRC%\hde\hde64.c"
"%OUT%\cl.exe" /nologo /utf-8 /TP /c /O1 /GF /Gy /MT %INC% SC1Subtitle.cpp
"%OUT%\link.exe" /nologo /dll /out:SC1Subtitle.asi /export:InitializeASI ^
  /libpath:"%MSVC%\lib\x86" /libpath:"%SDK%\Lib\10.0.26100.0\ucrt\x86" /libpath:"%SDK%\Lib\10.0.26100.0\um\x86" ^
  buffer.obj hook.obj trampoline.obj hde32.obj hde64.obj SC1Subtitle.obj user32.lib
del /q buffer.obj hook.obj trampoline.obj hde32.obj hde64.obj SC1Subtitle.obj >nul 2>&1
echo.
echo Built SC1Subtitle.asi
endlocal
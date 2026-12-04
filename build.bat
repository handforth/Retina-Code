@echo off
rem Builds the Qt frontend for Windows into build\RetinaCode.exe. "build.bat release" builds it into
rem build\release\RetinaCode.exe instead, with RELEASE_BUILD defined, which leaves out the memory readout.
rem Edit these two paths if Qt or Visual Studio is installed somewhere else, or set them before running this.
if not defined QT set QT=C:\Qt\6.12.1\msvc2022_64
if not defined VCVARS set VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat

setlocal
cd /d "%~dp0"
if not exist build mkdir build
set OUT=build
set DEFINES=
if "%~1"=="release" (
    set OUT=build\release
    set DEFINES=/DRELEASE_BUILD
)
if not exist %OUT% mkdir %OUT%

rem Load the MSVC compiler unless this prompt already has it.
where cl >nul 2>nul || call "%VCVARS%" >nul

rem Qt's runtime: three libraries and the Windows platform plugin, copied next to the exe once.
if not exist build\platforms mkdir build\platforms
if not exist build\Qt6Core.dll copy "%QT%\bin\Qt6Core.dll" build >nul
if not exist build\Qt6Gui.dll copy "%QT%\bin\Qt6Gui.dll" build >nul
if not exist build\Qt6Widgets.dll copy "%QT%\bin\Qt6Widgets.dll" build >nul
if not exist build\platforms\qwindows.dll copy "%QT%\plugins\platforms\qwindows.dll" build\platforms >nul

rem Qt's image plugins for the Markdown preview: JPEG, GIF and SVG, which needs Qt6Svg. Each loads only when an image of
rem its kind is shown; PNG is built into Qt6Gui.
if not exist build\imageformats mkdir build\imageformats
for %%P in (qjpeg qgif qsvg) do if not exist build\imageformats\%%P.dll copy "%QT%\plugins\imageformats\%%P.dll" build\imageformats >nul
if not exist build\Qt6Svg.dll copy "%QT%\bin\Qt6Svg.dll" build >nul

rc /nologo /fo build\retina-code.res resources\retina-code.rc

rem One translation unit: main_qt.cpp includes everything else. The editor also uses three of Qt's private headers,
rem which live under the version-numbered folders.
cl /nologo /O2 /std:c++20 /utf-8 /permissive- /Zc:__cplusplus /MD /EHs-c- /D_HAS_EXCEPTIONS=0 ^
   /DNDEBUG /DQT_NO_DEBUG /DUNICODE /D_UNICODE ^
   /I "%QT%\include" /I "%QT%\include\QtCore" /I "%QT%\include\QtGui" /I "%QT%\include\QtWidgets" ^
   /I "%QT%\include\QtCore\6.12.1" /I "%QT%\include\QtCore\6.12.1\QtCore" ^
   /I "%QT%\include\QtGui\6.12.1" /I "%QT%\include\QtGui\6.12.1\QtGui" ^
   %DEFINES% source\main_qt.cpp build\retina-code.res /Fo%OUT%\ /Fe%OUT%\RetinaCode.exe ^
   /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /INCREMENTAL:NO /MANIFEST:NO ^
   /LIBPATH:"%QT%\lib" Qt6Core.lib Qt6Gui.lib Qt6Widgets.lib winhttp.lib delayimp.lib /DELAYLOAD:winhttp.dll

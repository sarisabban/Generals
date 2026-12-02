@echo off
rem play.bat: builds the game when needed and starts it in this window (Windows)
rem
rem   play.bat                                            play
rem   play.bat "<expansion folder>" "<Generals folder>"   play with your own copy of the game's data
rem   play.bat --server [options]                         run the online lobby server
rem
rem Needs w64devkit (a free, portable C++ compiler kit, nothing to install): unzip it
rem to C:\w64devkit, or anywhere with its bin folder on PATH. It runs play.sh, the same
rem script as on macOS and Linux.
setlocal
set "PATH=%PATH%;C:\w64devkit\bin;%USERPROFILE%\w64devkit\bin"
where sh.exe >nul 2>nul && where g++.exe >nul 2>nul && goto :run
echo w64devkit is needed to build the game: https://github.com/skeeto/w64devkit/releases
echo Unzip it to C:\w64devkit (or put its bin folder on PATH) and start play.bat again.
exit /b 1
:run
rem A new version, downloaded and its signature checked by the game when it last closed
rem (game/update.cpp), is installed before play.sh starts. The lines in brackets are read
rem all at once, so the update can also replace this file.
(
	if exist "%~dp0user\update\ready" if exist "%~dp0user\build\game.exe" "%~dp0user\build\game.exe" --install-update
	sh.exe "%~dp0play.sh" %*
	exit /b
)

@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=arm64 || exit /b 1
"C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\amd64\MSBuild.exe" "C:\Users\nrtcht\source\repos\WoA-lime\build\WoA-lime.sln" /p:Configuration=Debug /p:Platform=ARM64 /m
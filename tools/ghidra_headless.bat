@echo off
rem Run Ghidra headless with Java 21 and native Windows paths.
rem Usage: ghidra_headless.bat <args...>
set "JAVA_HOME=C:\Program Files\Java\jdk-21.0.12.1"
set "PATH=%JAVA_HOME%\bin;%PATH%"
cd /d "D:\Games\mentahan\ghidra_12.1.4_PUBLIC"
call support\analyzeHeadless.bat %*
exit /b %ERRORLEVEL%

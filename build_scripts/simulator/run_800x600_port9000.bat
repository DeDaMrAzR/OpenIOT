@setlocal
@pushd "%~dp0..\.." || exit /b 1
openBeken_win32.exe -runUnitTests 0 -w 800 -h 600 -port 9000
@set "simulatorExitCode=%errorlevel%"
@popd
@exit /b %simulatorExitCode%
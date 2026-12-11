@setlocal
@pushd "%~dp0..\.." || exit /b 1
openBeken_win32.exe -runUnitTests 0 -w 1600 -h 900
@set "simulatorExitCode=%errorlevel%"
@popd
@exit /b %simulatorExitCode%
@echo off
setlocal DisableDelayedExpansion
pushd "%~dp0.." || exit /b 1
call "%~dp0build_ln882h.bat" %*
set "buildExitCode=%errorlevel%"
popd
exit /b %buildExitCode%

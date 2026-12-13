@echo off
setlocal
pushd "%~dp0" || exit /b 1
echo Testing DirectShow delivery without registering the filter...
pf-frc-check.exe
if errorlevel 1 goto failed
if exist pf-stream-tests.exe (
  echo Testing the Vulkan stream and DirectShow motion compensation...
  pf-stream-tests.exe --vulkan
  if errorlevel 1 goto failed
  pf-frc-check.exe --vulkan
  if errorlevel 1 goto failed
)
echo Checking the connection to the installed 64-bit MPC Video Renderer...
pf-frc-check.exe --mpcvr
if errorlevel 1 goto failed
echo All selected checks passed. Playback and display timing still need to be tested.
popd
pause
exit /b 0
:failed
echo Check failed. Save the message and HRESULT above.
popd
pause
exit /b 1

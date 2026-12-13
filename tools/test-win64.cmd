@echo off
setlocal
pushd "%~dp0" || exit /b 1
echo Checking CPU and Vulkan output parity...
pf-tests.exe --vulkan
if errorlevel 1 goto fail
echo Benchmarking 1080p 24 to 60 synthetic pan. No decoding or display.
pf-bench.exe --vulkan
if errorlevel 1 goto fail
echo Done. Check the GPU name and interval p95_ms.
popd
pause
exit /b 0
:fail
echo Test failed. Please save the error text above.
popd
pause
exit /b 1

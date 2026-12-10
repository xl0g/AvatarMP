@echo off
setlocal
if "%~1"=="" goto usage
set "AVATARMP_ARCH=%~2"
if not "%AVATARMP_ARCH%"=="32" if not "%AVATARMP_ARCH%"=="64" goto usage
set "AVATARMP_TARGET=x64"
set "AVATARMP_VCVARS=amd64"
set "AVATARMP_SUFFIX=-64"
if "%AVATARMP_ARCH%"=="32" (
    set "AVATARMP_TARGET=x86"
    set "AVATARMP_VCVARS=amd64_x86"
    set "AVATARMP_SUFFIX="
)
set "AVATARMP_CONFIG=%~3"
if not defined AVATARMP_CONFIG set "AVATARMP_CONFIG=Debug"
set "AVATARMP_BUILD=build%AVATARMP_SUFFIX%"
if "%AVATARMP_CONFIG%"=="Release" set "AVATARMP_BUILD=build-prod%AVATARMP_SUFFIX%"
if "%AVATARMP_CONFIG%"=="RelWithDebInfo" set "AVATARMP_BUILD=build-release%AVATARMP_SUFFIX%"
if not "%AVATARMP_CONFIG%"=="Debug" if not "%AVATARMP_CONFIG%"=="Release" if not "%AVATARMP_CONFIG%"=="RelWithDebInfo" goto usage
if not defined VSCMD_ARG_TGT_ARCH (
    call :setup_msvc
    if errorlevel 1 exit /b 1
)
if not "%VSCMD_ARG_TGT_ARCH%"=="%AVATARMP_TARGET%" (
    echo An %AVATARMP_TARGET% compiler environment is required; detected "%VSCMD_ARG_TGT_ARCH%".
    exit /b 1
)
pushd "%~dp0.."
chcp 65001 >nul
rem Where the Framework comes from (cmake/FrameworkBootstrap.cmake): the pinned SDK release by
rem default, FW_SDK_ROOT for a locally installed SDK, FW_SOURCE_DIR to build it from a checkout.
rem Both are cache entries, so switching modes clears the other one instead of letting a stale
rem value win in an existing build tree. The pinned archive is shared by the 32- and 64-bit trees
rem (it carries both architectures) unless FW_SDK_CACHE_DIR points elsewhere.
if not defined FW_SDK_CACHE_DIR set "FW_SDK_CACHE_DIR=%CD%/builds/framework-sdk"
set "AVATARMP_FRAMEWORK_ARGS=-UFW_SDK_ROOT -UFW_SOURCE_DIR"
if defined FW_SDK_ROOT set "AVATARMP_FRAMEWORK_ARGS=-DFW_SDK_ROOT=%FW_SDK_ROOT% -UFW_SOURCE_DIR"
if defined FW_SOURCE_DIR set "AVATARMP_FRAMEWORK_ARGS=-DFW_SOURCE_DIR=%FW_SOURCE_DIR% -UFW_SDK_ROOT"
rem Developer surfaces (code/client/CMakeLists.txt): ON unless AVATARMP_DEV says otherwise, given on every
rem configure so that a published build (AVATARMP_DEV=OFF) does not stay in the cache.
if not defined AVATARMP_DEV set "AVATARMP_DEV=ON"
cmake -S . -B "builds\%AVATARMP_BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=%AVATARMP_CONFIG% -DBUILD_SHARED_LIBS=OFF -DCMAKE_MAKE_PROGRAM="%CD%\scripts\ninja_utf8.cmd" -DCMAKE_PROJECT_INCLUDE_BEFORE="%CD%\cmake\MSVCUtf8.cmake" %AVATARMP_FRAMEWORK_ARGS% -DAVATARMP_DEV=%AVATARMP_DEV% %AVATARMP_CMAKE_ARGS%
if errorlevel 1 goto failed
cmake --build "builds\%AVATARMP_BUILD%" --target "%~1" --parallel %CMAKE_BUILD_PARALLEL_LEVEL%
if errorlevel 1 goto failed
popd
exit /b 0
:failed
popd
exit /b 1
:usage
echo Usage: builds\build.bat ^<target^> ^<32^|64^> [Debug^|Release^|RelWithDebInfo]
echo   FW_SDK_ROOT=^<dir^>    build against a locally installed Framework SDK
echo   FW_SOURCE_DIR=^<dir^>  build the Framework from a checkout as a subdirectory
exit /b 2
:setup_msvc
set "AVATARMP_VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%AVATARMP_VSWHERE%" (
    echo Visual Studio Build Tools not found. Use an x64 developer prompt.
    exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%AVATARMP_VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "AVATARMP_VS_ROOT=%%i"
if not defined AVATARMP_VS_ROOT exit /b 1
call "%AVATARMP_VS_ROOT%\VC\Auxiliary\Build\vcvarsall.bat" %AVATARMP_VCVARS%
exit /b %errorlevel%

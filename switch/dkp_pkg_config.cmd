@echo off
setlocal
set "PKG_CONFIG_DIR="
set "PKG_CONFIG_PATH="
set "PKG_CONFIG_SYSROOT_DIR="
set "PKG_CONFIG_LIBDIR=C:/devkitPro/portlibs/switch/lib/pkgconfig"
if "%1"=="--version" (
    "C:\Users\Aykhan\Documents\recomps\mc3dub\msys64\clang64\bin\pkg-config.exe" --version
    exit /b %ERRORLEVEL%
)
"C:\Users\Aykhan\Documents\recomps\mc3dub\msys64\clang64\bin\pkg-config.exe" --static --define-variable=prefix=C:/devkitPro/portlibs/switch %*
exit /b %ERRORLEVEL%

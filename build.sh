#!/bin/sh
# Builds PlugControl.exe (cross-compiled with mingw-w64) and runs the engine tests.
set -e
cd "$(dirname "$0")"
mkdir -p build
CC=x86_64-w64-mingw32-gcc
WFLAGS="-std=c11 -Wall -Wextra -Wshadow -Werror -Wno-unused-parameter -Wno-cast-function-type"
DEFS="-DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -D__USE_MINGW_ANSI_STDIO=1"
x86_64-w64-mingw32-windres -I res -I src res/app.rc -O coff -o build/app_res.o
$CC $WFLAGS $DEFS -Os -ffunction-sections -municode -mwindows -Ivendor -Isrc \
  src/pc_win.c src/pc_engine.c src/pc_core.c vendor/cJSON.c build/app_res.o -o build/PlugControl.exe \
  -s -Wl,--gc-sections -static-libgcc -lwinhttp -lcomctl32 -lgdi32 -lshell32 -ladvapi32 -lbcrypt -lole32 -luser32 -luuid -lmsimg32 -lcrypt32 -lwtsapi32 -lkernel32
T="-std=c11 -Wall -Wextra -Wshadow -Werror -Wno-unused-parameter -O1 -g -fsanitize=address,undefined -Ivendor -Isrc"
gcc $T src/pc_core.c src/pc_engine.c vendor/cJSON.c tests/test_engine.c -o build/test_engine
gcc $T src/pc_core.c tests/cookietest.c -o build/cookietest
./build/test_engine | grep -v "^    log"
node tests/verify.js | tail -1
ls -l build/PlugControl.exe
# installer: setup.exe carries PlugControl.exe and README.txt
cat > build/setup.rc <<RC
#include <windows.h>
#include "pc_version.h"
1 ICON "$(pwd)/res/plug.ico"
CREATEPROCESS_MANIFEST_RESOURCE_ID RT_MANIFEST "$(pwd)/res/setup.manifest"
101 RCDATA "$(pwd)/build/PlugControl.exe"
102 RCDATA "$(pwd)/README.txt"
VS_VERSION_INFO VERSIONINFO
FILEVERSION PC_VER_MAJ,PC_VER_MIN,PC_VER_PAT,0
PRODUCTVERSION PC_VER_MAJ,PC_VER_MIN,PC_VER_PAT,0
FILEOS VOS_NT_WINDOWS32
FILETYPE VFT_APP
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "FileDescription", "Plug Control setup"
      VALUE "ProductName", "Plug Control"
      VALUE "FileVersion", PC_VERSION_RC
      VALUE "ProductVersion", PC_VERSION_RC
      VALUE "OriginalFilename", "PlugControlSetup.exe"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
RC
x86_64-w64-mingw32-windres -I src build/setup.rc -O coff -o build/setup_res.o
$CC $WFLAGS $DEFS -Os -ffunction-sections -municode -mwindows -Isrc src/setup.c build/setup_res.o -o build/PlugControlSetup.exe \
  -s -Wl,--gc-sections -static-libgcc -lcomctl32 -lgdi32 -lshell32 -ladvapi32 -lole32 -luser32 -luuid -lkernel32
ls -l build/PlugControlSetup.exe

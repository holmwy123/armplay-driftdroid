"""Make Termux's CMake behave as on a Linux PC when it cross-builds with the NDK toolchain file.

CMake's own Android modules treat an Android host as a native Termux build: versioned sonames
(libpng16.so.16), RUNPATHs pointing at the build folders, no NDK flags, and "builds hosted on
Android not supported" for NDK host tags. ArmPlay always builds with the NDK toolchain file, so
whenever one is given these modules now take the same path as on a Linux PC. Builds without a
toolchain file keep CMake's native behaviour. The phone's NDK layout uses the folder name
linux-x86_64 for its (Android) host tools.
"""
import pathlib
import sys

d = pathlib.Path(sys.argv[1])


def patch(path, old, new):
    t = path.read_text()
    if t.count(old) != 1:
        sys.exit(f"{path}: expected exactly one {old!r}")
    path.write_text(t.replace(old, new))
    print("patched", path)


native = 'if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Android")'
for name in ("Android.cmake", "Android-Clang.cmake", "Android-Determine.cmake", "Android-Initialize.cmake"):
    patch(d / name, native, 'if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Android" AND NOT CMAKE_TOOLCHAIN_FILE)')

patch(d / "Android" / "Determine-Compiler.cmake",
      'elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Android")',
      'elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Android" AND CMAKE_TOOLCHAIN_FILE)\n'
      '  set(_ANDROID_HOST_EXT "")\n'
      'elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Android")')

patch(d / "Android-Determine.cmake",
      '  elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")\n',
      '  elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Android")\n'
      '    set(CMAKE_ANDROID_NDK_TOOLCHAIN_HOST_TAG "linux-x86_64")\n'
      '  elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")\n')

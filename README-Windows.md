# Windows Cross-Compilation

This project supports cross-compiling from Linux to Windows using MinGW-w64.

## Prerequisites

```bash
# Install MinGW-w64 cross-compiler
sudo apt install g++-mingw-w64-x86-64 binutils-mingw-w64-x86-64

# (Optional) Install Wine for testing
sudo apt install wine64
```

## Building

### Using CMake Presets (Recommended)

```bash
# Configure and build for Windows
cmake --preset windows
cmake --build --preset windows
```

The output binary will be at `build/windows/cubica.exe`.

### Manual Build

```bash
mkdir -p build/windows && cd build/windows
cmake .. \
    -DCMAKE_TOOLCHAIN_FILE=../cmake/toolchain-mingw-w64-x86_64.cmake \
    -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

## Distribution

Copy the following to a Windows machine:
- `cubica.exe` (the main executable)
- `shaders/` directory
- `assets/` directory

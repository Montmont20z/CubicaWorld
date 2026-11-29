# Windows Cross-Compilation

This project supports cross-compiling from Linux to Windows using MinGW-w64.

## Prerequisites

### 1. Install MinGW-w64 cross-compiler and dependencies

```bash
sudo apt install g++-mingw-w64-x86-64 binutils-mingw-w64-x86-64 \
    libglfw3-dev:amd64 libglm-dev libgl-dev
```

> **Note:** On Debian/Ubuntu, you may need to enable the `amd64` architecture for system packages:
> ```bash
> sudo dpkg --add-architecture amd64
> sudo apt update
> ```

### 2. (Optional) Install Wine for testing

```bash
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

## Running

### On Linux (using Wine)

```bash
# Run the built executable with Wine
wine build/windows/cubica.exe

# Or run the packaged version
cd build/windows/package
wine cubica.exe
```

### On Windows

Copy the release package to a Windows machine and run:

```cmd
cubica.exe
```

Or double-click `cubica.exe` in File Explorer.

## Distribution

### Create a Release Package

```bash
# Build and package
cmake --preset windows
cmake --build --preset windows --target package
```

This creates `build/windows/cubica-windows-x86_64.zip` containing:
- `cubica.exe`
- `shaders/`
- `assets/`
- `README-Windows.md`

### Manual Distribution

Copy the following to a Windows machine:
- `cubica.exe` (the main executable)
- `shaders/` directory
- `assets/` directory

No additional runtime dependencies are needed — the binary is statically linked.

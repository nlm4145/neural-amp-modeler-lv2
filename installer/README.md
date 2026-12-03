# NAM Workstation Windows Installer

This directory contains the Inno Setup script for packaging **NAM Workstation Standalone** and the **neural_amp_modeler.lv2** plugin for 64-bit Windows systems.

## Prerequisites

- [Inno Setup 6](https://jrsoftware.org/isdl.php) (or install via `choco install innosetup` / `winget install JRSoftware.InnoSetup`)
- A completed Windows build (e.g. in `build-win` or `build`) containing:
  - `src/NAM Workstation.exe`
  - `neural_amp_modeler.lv2/` (containing `.dll`, `.ttl`, and `manifest.ttl`)

## Building the Installer

### Using `iscc` (Command line)

From the project root:

```cmd
iscc /DBuildDir=build-win installer\NAMWorkstation_Installer.iss
```

Or from the `installer` directory:

```cmd
cd installer
iscc /DBuildDir=..\build-win NAMWorkstation_Installer.iss
```

The resulting installer executable will be generated at:
`installer\Output\NAMWorkstation_Setup_x64.exe`

## Features

- **Component Selection**:
  - Full Installation (Standalone + LV2 Plugin)
  - Standalone Application Only (`C:\Program Files\NAM Workstation\NAM Workstation.exe`)
  - LV2 Plugin Only (`C:\Program Files\Common Files\LV2\neural_amp_modeler.lv2\`)
  - Custom Selection
- **Desktop & Start Menu Shortcuts** with optional desktop icon task
- **Uninstaller integration** registered in Windows Apps & Features
- **Post-install launch** option to start NAM Workstation immediately
- **Preset directory initialization** for `%APPDATA%\NAM Workstation`

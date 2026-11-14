# Html-TADS

[![build](https://github.com/captain-mayhem/htmltads/actions/workflows/build.yml/badge.svg)](https://github.com/captain-mayhem/htmltads/actions/workflows/build.yml)

The whole project is licensed under GPLv3. This is possible thanks
to Michael J. Roberts who gave his permission to publish this project
completely under the GPL license.
Therefore, the old, more restrictive license terms of the HTML TADS
freeware license no longer apply to HTML TADS.

This repository depends on [tads-runner](https://github.com/captain-mayhem/tads-runner), which is licensed under GPL-2.0

The original htmlt3 interpreter is kept in this repository.
A modernized, platform independent version using
GLFW/OpenGL/ImGui instead of Win32/GDI APIs is available here:
[guitads repository](https://github.com/captain-mayhem/guitads).

## How to build

### Prerequisites to install
- Visual Studio 2022 or 2026 with C++ Compiler
- CMake (Version 4.x recommended, Version >= 3.19 required)
- git

### Directory setup
- git clone https://github.com/captain-mayhem/tads-runner.git
- git clone https://github.com/captain-mayhem/htmltads.git
- create an empty folder parallel to the two git repositories as build directory, e.g. build_tads

`dependencies.txt` pins the tads-runner commit that belongs to an htmltads commit (only htmltads is
tagged for releases). Configuring warns when your tads-runner checkout differs from it. To build exactly
the pinned commit, e.g. for an older release:
- check out the htmltads commit or tag
- `cmake -P htmltads/cmake/deps.cmake checkout` (`status` shows pinned vs. checked out)

### Making a release
- set the new version in `HTMLTADS_VERSION` (`CMakeLists.txt`); it names the `HtmlTads64-<version>-<system>.zip`
  package, and the release workflow checks that the tag is `v<version>`
- commit and push tads-runner
- `cmake -P htmltads/cmake/deps.cmake update`, which writes its current commit to `dependencies.txt`
  (it refuses while tads-runner has uncommitted changes or unpushed commits)
- commit `dependencies.txt`, then tag htmltads (`v*`) and push the tag; the release workflow builds the
  pinned commit, and fails if it doesn't match

### Build instructions
- Open a Visual Studio "x64 Native Tools Command Prompt"
- enter your build directory (cd build_tads)
- Call CMake: cmake -DCMAKE_INSTALL_PREFIX=install ..\tads-runner
- This will create a Tads.sln solution file in your build Directory
- Double click on it to open Visual Studio
- In the drop down, switch from "Debug" to "Release" (unless you want to build a Debug version)
- Build solution
- Build the target INSTALL to create the folder named install in the build directory that contains the build result
- To create a zip file, you can build the PACKAGE target

# Third-party notices

The engine's own code and content are under the [MIT License](LICENSE). These parts come from others and keep their own terms:

| Part | Where | Terms |
|---|---|---|
| **Microsoft DirectStorage** headers | `External/DirectStorage/include` | MIT: [LICENSE-CODE.txt](External/DirectStorage/LICENSE-CODE.txt) |
| **Microsoft DirectStorage** DLLs. Not in this repository; `Tools/fetch_directstorage.ps1` gets them from nuget.org | `External/DirectStorage/bin` | Microsoft Software License Terms: [LICENSE.txt](External/DirectStorage/LICENSE.txt), [NOTICES.txt](External/DirectStorage/NOTICES.txt) |

The build also copies `dxcompiler.dll` and `dxil.dll` from the installed Windows SDK next to the programs. They are not in this repository.

Papers and talks behind the techniques are named in the source files and shaders.

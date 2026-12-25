# Third-party notices

The engine's own code and content are under the [MIT License](LICENSE). These parts come from others and keep their own terms:

| Part | Where | Terms |
|---|---|---|
| Characters and clips from **Microsoft Rocketbox**, converted to glTF | `Content/Cove/People`, `Content/Valley/People` | MIT, Copyright (c) 2020 Microsoft: [LICENSE.md](Content/Cove/People/LICENSE.md) |
| **Microsoft DirectStorage** headers | `External/DirectStorage/include` | MIT: [LICENSE-CODE.txt](External/DirectStorage/LICENSE-CODE.txt) |
| **Microsoft DirectStorage** DLLs. Not in this repository; `Tools/fetch_directstorage.ps1` gets them from nuget.org | `External/DirectStorage/bin` | Microsoft Software License Terms: [LICENSE.txt](External/DirectStorage/LICENSE.txt), [NOTICES.txt](External/DirectStorage/NOTICES.txt) |
| Models and textures from **[Poly Haven](https://polyhaven.com)**. Not in this repository; the scripts in `Tools/samples` get them. They can be seen in some of the pictures | `Content/External/PolyHaven` | CC0 |

The build also copies `dxcompiler.dll` and `dxil.dll` from the installed Windows SDK next to the programs. They are not in this repository.

Papers and talks behind the techniques are named in the documents of each phase in [`Docs`](Docs) and in the shaders.

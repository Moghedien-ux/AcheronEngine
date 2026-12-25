Microsoft DirectStorage 1.4.0 for x64, unchanged, from the NuGet package `Microsoft.Direct3D.DirectStorage` (nuget.org).
sha256 of the package: 0838e7f71b14acfbd1ac7ecc5e943f6c95e4f4e679e8a67f8ff6e7c102414321. `fetch_directstorage.ps1` gets the two DLLs from that package.

Only `Engine/Source/Content/StorageApi.cpp` and `AsyncFileReader.cpp` use it. The DLLs are loaded at run time; without them the engine reads
files with its own thread and writes packages uncompressed. `distributable_files.txt` names what may go along with a game.

# Things to keep updated

Every version is pinned, so nothing here updates itself. Versions are where they're pinned, not in this list.

## Every release

These read files or replies from outside the game, so an old one can be a security hole. Check for a newer release and read its security notes.

| What | Reads | Pinned in |
|---|---|---|
| curl (Windows only; Linux takes its headers) | the online service's replies | `CMakeLists.txt`, `curl`. Its known holes: https://curl.se/docs/security.html |
| ogg, vorbis, opus, opusfile | custom songs' audio | `CMakeLists.txt` |
| stb | pictures loaded from files | `CMakeLists.txt` |
| libchdr, with its lzma, miniz and zstd | disc images | `lib/libchdr` submodule |
| libmpeg2 | the disc's videos | `CMakeLists.txt` |

macOS's and Linux's curl and every system's certificates are the system's to update.

## A few times a year

Update when something needs it: a new macOS or Windows, a controller or GPU bug.

| What | Pinned in |
|---|---|
| SDL3 (window, audio, controllers) | `CMakeLists.txt` |
| MoltenVK (Vulkan on macOS) | `CMakeLists.txt` |
| Vulkan-Headers, volk, vk-bootstrap (the same Vulkan version together), VulkanMemoryAllocator, glslang | `CMakeLists.txt` |
| signalsmith-stretch, and the signalsmith-linear it is made for | `CMakeLists.txt` |
| PS2Recomp, our fork, and raylib and the rest it fetches | `lib/PS2Recomp` submodule |
| llvm-mingw (Windows compiler), wayland-scanner | `tools/ghc.py` |
| CMake, Ninja and the Python packages | `requirements.txt` |
| Python | `.python-version` |
| clang for Linux | `.github/linux-deps.sh` |
| GitHub's own actions | `.github/workflows/` |

## With a date

| What | When | Then |
|---|---|---|
| Ubuntu 22.04, what the Linux build is made on | free updates end mid 2027 | move `.github/workflows/`, `.github/linux-deps.sh` and `tools/sysroot.py` to 24.04. Players on a glibc older than its 2.39 can't run the game after that |

After any of these: build all three systems (`tools/ghc.py build --all`), and `online_test` for curl.

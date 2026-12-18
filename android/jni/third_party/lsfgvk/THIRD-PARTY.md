# Third-Party Components in `aurora/lib/lsfg/lsfgvk`

This directory contains Android-only LSFG Vulkan frame generation and DXBC-to-SPIR-V shader translation
vendored from permissively licensed upstream projects. No proprietary shaders or `Lossless.dll` bytes are
included; shaders are extracted from the player's own `Lossless.dll` at runtime and cached in the app's
private cache directory.

| Directory | Upstream | Commit | License |
| --- | --- | --- | --- |
| `framegen/`, `extract/` | `https://github.com/FrankBarretta/lsfg-vk-android` (branch `release`) | `b55b1820c81294b62c787384462eaef9bb6d6e7d` | MIT (`LICENSE.md`, `framegen/LICENSE.md`) |
| `thirdparty/pe-parse/` | `https://github.com/trailofbits/pe-parse` | `31ac5966503689d5693cd9fb520bd525a8710e17` | MIT (`thirdparty/pe-parse/LICENSE`) |
| `thirdparty/dxbc/` | DXVK standalone DXBC compiler (`https://github.com/doitsujin/dxvk`, extracted via `The412Banner/Bannerlator`) | `5e78925beeedffa9899be09f23b5b5c4e480958a` | zlib/libpng (`thirdparty/dxbc/LICENSE.md`) |
| `thirdparty/volk/` | `https://github.com/zeux/volk` | `be3dbd49bf77052665e96b6c7484af855e7e5f67` | MIT (`thirdparty/volk/LICENSE.md`) |

Local modifications (marked with `// BULLY:`):
- `framegen/src/core/instance.cpp`: initialize volk through `aurora_custom_vulkan_loader()` when a custom
  Vulkan driver (Turnip via libadrenotools) is active on Android.
- `extract/include/extract/extract.hpp`, `extract/src/extract/extract.cpp`: accept explicit `dllPath`
  and expose `validateDll()` without depending on `toml11` or the Vulkan layer config.

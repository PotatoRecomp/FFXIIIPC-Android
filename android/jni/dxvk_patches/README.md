# DXVK patches

Our changes to [DXVK-Native 1.9.2b](https://github.com/Joshua-Ashton/dxvk-native) for Android GPUs. What is built from them is not the original software.

- `android.patch` changes 15 files a little: code for ARM, vertex formats mobile drivers can read, optional GPU features, presenting on a rotated screen, equal states for equal pictures (`ff13_pipeline_form.h`), and going on after a GPU crash.
- The `.cpp` files replace an original file as a whole, or add to DXVK. `../dxvk/CMakeLists.txt` lists which one replaces which.

To change `android.patch`, edit the unpacked sources in `build/android-native/arm64-v8a/deps/dxvk/tree` and write the new differences to the original files into the patch. The next build unpacks everything again.

DXVK is Copyright (c) 2017-2021 Philip Rebohle and (c) 2019-2021 Joshua Ashton, under the zlib/libpng license: [LICENSES/DXVK-zlib.txt](../../../LICENSES/DXVK-zlib.txt).

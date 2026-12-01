# Third-Party Notices

**QuestAmbiPlayer** is licensed under the **GNU General Public License v3.0** (`LICENSE`).
When building from source or redistributing binaries (such as `AmbiPlayer.apk`), the following third-party components and attributions apply:

---

## 1. Google Resonance Audio
- **Upstream:** https://github.com/resonance-audio/resonance-audio
- **License:** Apache License, Version 2.0
- **Copyright:** Copyright 2018 Google Inc. All Rights Reserved.
- **Role:** Real-time Ambisonics rotation and binaural decoding (`BinauralSurroundRenderer`).

## 2. SADIE HRTF Database
- **Bundled inside:** `resonance-audio/third_party/SADIE_hrtf_database`
- **License:** Apache License, Version 2.0
- **Origin:** Spatial Audio for Domestic Interactive Entertainment (SADIE), University of York.
- **Role:** Binaural HRIR/HRTF datasets used by Resonance Audio's spherical harmonic binaural decoder.

## 3. Khronos OpenXR Loader for Android
- **Maven Artifact:** `org.khronos.openxr:openxr_loader_for_android`
- **Upstream:** https://github.com/KhronosGroup/OpenXR-SDK-Source
- **License:** Apache License, Version 2.0
- **Copyright:** Copyright (c) The Khronos Group Inc.
- **Role:** OpenXR session management, equirectangular composition layers (`XR_KHR_composition_layer_equirect2`), and Touch controller input bindings.

## 4. Android NDK `android_native_app_glue`
- **Origin:** Android Open Source Project (AOSP) / Android NDK
- **License:** Apache License, Version 2.0
- **Role:** NativeActivity lifecycle and looper integration (`main.cpp`).

## 5. Eigen (v3.4.0)
- **Upstream:** https://gitlab.com/libeigen/eigen
- **License:** Mozilla Public License, Version 2.0 (MPL-2.0)
- **Role:** Linear algebra library required by Google Resonance Audio.

## 6. PFFFT (Pretty Fast FFT)
- **Upstream:** https://bitbucket.org/jpommier/pffft
- **License:** FFTPACKv5 / 3-clause BSD-style License
- **Copyright:** Copyright (c) 2013 Julien Pommier, based on FFTPACKv4 / FFTPACKv5 (UCAR / NCAR).
- **Role:** SIMD FFT routines required by Google Resonance Audio.

## 7. FB360 / TBE to AmbiX Conversion Matrix
- **Reference:** https://www.angelofarina.it/TBE-conversion-new.htm
- **Attribution:** The inverse conversion matrix used in `tools/prepare_video.sh` to convert 8-channel / 10-channel Two Big Ears (FB360) spatial audio into 2nd-order AmbiX (ACN/SN3D) is based on Angelo Farina's published AmbiX–TBE transformation coefficients.

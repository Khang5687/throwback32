# Provenance: Khronos API registries

## vk.xml v1.3.275

- Source: Khronos Vulkan-Docs, `xml/vk.xml`, tag `v1.3.275`, unmodified.
- License: Apache-2.0 OR MIT (SPDX line in the file header), Copyright 2015-2024 The Khronos Group Inc.
- Version matches the NDK 29 Vulkan headers (`VK_HEADER_VERSION 275`), so the generated thunks and the guest's headers describe the same structures.
- Read at build time by `tools/gen_vulkan_thunks.py` (`runtime/CMakeLists.txt`) to generate the Vulkan bridge's 32-to-64-bit thunks.

## gl.xml and egl.xml (added by Throwback32)

- gl.xml: Khronos OpenGL-Registry, `xml/gl.xml`, commit `6af574a14089ccfee87efe230ebcdd8742859813`, unmodified.
- egl.xml: Khronos EGL-Registry, `api/egl.xml`, commit `8e56e86e65687697ef54114cdb1afabdfac756bf`, unmodified.
- License: Apache-2.0 (SPDX line in each file header), Copyright 2013-2026 The Khronos Group Inc.
- Read at build time by `tools/gen_gles_thunks.py` (`runtime/CMakeLists.txt`) to generate the GLES/EGL extension, ES 1.1 and EGL 1.5 entry points and the extension tables (`runtime/src/hle/guest_gles_ext.cpp`).

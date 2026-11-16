# Provenance: Vulkan registry vk.xml v1.3.275

- Source: Khronos Vulkan-Docs, `xml/vk.xml`, tag `v1.3.275`, unmodified.
- License: Apache-2.0 OR MIT (SPDX line in the file header), Copyright 2015-2024 The Khronos Group Inc.
- Version matches the NDK 29 Vulkan headers (`VK_HEADER_VERSION 275`), so the generated thunks and the guest's headers describe the same structures.
- Read at build time by `tools/gen_vulkan_thunks.py` (`runtime/CMakeLists.txt`) to generate the Vulkan bridge's 32-to-64-bit thunks.

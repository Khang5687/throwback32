#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Generates the 32->64-bit Vulkan bridge from the Khronos registry (vk.xml).

The guest is ARMv7 (AAPCS, softfp, 4-byte pointers); the host is the device's
own 64-bit Vulkan loader. Guest memory is one flat arena, so host code reads a
guest pointer as arena base + address. What has to be converted is every struct
whose layout differs between the two ABIs: anything holding a pointer, a size_t,
a dispatchable handle or a function pointer. Every extensible struct has pNext,
so all of those are converted; pointer-free structs keep one layout on both
sides (ARMv7 EABI and AArch64 both align 64-bit members to 8) and pass through.

Outputs:
  --host   C++ included by runtime/src/hle/guest_vulkan.cpp: guest sizes, the
           In_/Out_ converters, the pNext chain switches, dispatch tables, one
           thunk per command and the command list.
  --check  C for the guest compiler: _Static_assert on the guest offset and size
           of every converted struct, so a wrong layout model fails the build.

Prior art: Wine's winevulkan make_vulkan (vk.xml -> per-struct converters and a
per-call conversion context) and FEX-Emu's layout comparison. Written fresh.

Usage: gen_vulkan_thunks.py --registry vk.xml --host out.inc --check out.c
"""

from __future__ import annotations

import argparse
import re
import sys
import xml.etree.ElementTree as ET

CORE_VERSIONS = ["VK_VERSION_1_0", "VK_VERSION_1_1", "VK_VERSION_1_2", "VK_VERSION_1_3"]

# Extensions a 32-bit Android game or emulator asks for. One whose commands or
# structs the bridge cannot convert is dropped with a reason on stderr.
EXTENSIONS = """
VK_KHR_surface VK_KHR_android_surface VK_KHR_get_physical_device_properties2
VK_ANDROID_external_memory_android_hardware_buffer
VK_KHR_get_surface_capabilities2 VK_KHR_external_memory_capabilities
VK_KHR_external_semaphore_capabilities VK_KHR_external_fence_capabilities
VK_KHR_surface_protected_capabilities VK_EXT_swapchain_colorspace VK_GOOGLE_surfaceless_query
VK_KHR_device_group_creation
VK_KHR_swapchain VK_KHR_maintenance1 VK_KHR_maintenance2 VK_KHR_maintenance3 VK_KHR_maintenance4
VK_KHR_maintenance5 VK_KHR_dedicated_allocation VK_KHR_get_memory_requirements2 VK_KHR_bind_memory2
VK_KHR_create_renderpass2 VK_KHR_image_format_list VK_KHR_driver_properties
VK_KHR_timeline_semaphore VK_KHR_dynamic_rendering VK_KHR_descriptor_update_template
VK_KHR_sampler_mirror_clamp_to_edge VK_KHR_shader_float16_int8 VK_KHR_16bit_storage
VK_KHR_8bit_storage VK_KHR_multiview VK_KHR_depth_stencil_resolve VK_KHR_shader_draw_parameters
VK_KHR_storage_buffer_storage_class VK_KHR_variable_pointers VK_KHR_sampler_ycbcr_conversion
VK_KHR_relaxed_block_layout VK_KHR_draw_indirect_count VK_KHR_imageless_framebuffer
VK_KHR_separate_depth_stencil_layouts VK_KHR_uniform_buffer_standard_layout
VK_KHR_shader_subgroup_extended_types VK_KHR_spirv_1_4 VK_KHR_shader_float_controls
VK_KHR_vulkan_memory_model VK_KHR_buffer_device_address VK_KHR_synchronization2
VK_KHR_copy_commands2 VK_KHR_format_feature_flags2 VK_KHR_zero_initialize_workgroup_memory
VK_KHR_shader_terminate_invocation VK_KHR_shader_integer_dot_product
VK_KHR_shader_non_semantic_info VK_KHR_incremental_present VK_KHR_global_priority
VK_KHR_push_descriptor VK_KHR_shared_presentable_image VK_KHR_line_rasterization
VK_KHR_index_type_uint8 VK_KHR_vertex_attribute_divisor VK_KHR_load_store_op_none
VK_KHR_shader_clock VK_KHR_present_id VK_KHR_present_wait VK_KHR_shader_atomic_int64
VK_KHR_shader_subgroup_uniform_control_flow VK_KHR_workgroup_memory_explicit_layout
VK_KHR_fragment_shading_rate VK_KHR_device_group VK_KHR_external_memory
VK_KHR_external_semaphore VK_KHR_external_fence VK_KHR_shader_expect_assume
VK_KHR_shader_maximal_reconvergence VK_KHR_shader_quad_control VK_KHR_shader_subgroup_rotate
VK_KHR_shader_float_controls2 VK_KHR_dynamic_rendering_local_read
VK_EXT_descriptor_indexing VK_EXT_scalar_block_layout VK_EXT_host_query_reset
VK_EXT_inline_uniform_block VK_EXT_pipeline_creation_feedback VK_EXT_pipeline_creation_cache_control
VK_EXT_subgroup_size_control VK_EXT_texel_buffer_alignment VK_EXT_texture_compression_astc_hdr
VK_EXT_tooling_info VK_EXT_private_data VK_EXT_image_robustness VK_EXT_4444_formats
VK_EXT_extended_dynamic_state VK_EXT_extended_dynamic_state2 VK_EXT_extended_dynamic_state3
VK_EXT_vertex_attribute_divisor VK_EXT_index_type_uint8 VK_EXT_line_rasterization
VK_EXT_custom_border_color VK_EXT_robustness2 VK_EXT_sampler_filter_minmax
VK_EXT_shader_stencil_export VK_EXT_shader_viewport_index_layer VK_EXT_depth_clip_enable
VK_EXT_depth_clip_control VK_EXT_provoking_vertex VK_EXT_primitive_topology_list_restart
VK_EXT_global_priority VK_EXT_global_priority_query VK_EXT_filter_cubic VK_EXT_fragment_density_map
VK_EXT_fragment_density_map2 VK_EXT_shader_demote_to_helper_invocation VK_EXT_separate_stencil_usage
VK_EXT_memory_budget VK_EXT_memory_priority VK_EXT_conditional_rendering VK_EXT_transform_feedback
VK_EXT_blend_operation_advanced VK_EXT_queue_family_foreign
VK_EXT_rasterization_order_attachment_access VK_EXT_load_store_op_none VK_EXT_image_2d_view_of_3d
VK_EXT_color_write_enable VK_EXT_vertex_input_dynamic_state VK_EXT_multi_draw
VK_EXT_primitives_generated_query VK_EXT_pipeline_robustness VK_EXT_attachment_feedback_loop_layout
VK_EXT_attachment_feedback_loop_dynamic_state VK_EXT_non_seamless_cube_map
VK_EXT_border_color_swizzle VK_EXT_dynamic_rendering_unused_attachments
VK_EXT_mutable_descriptor_type VK_EXT_swapchain_maintenance1 VK_EXT_hdr_metadata
VK_EXT_sample_locations VK_EXT_shader_atomic_float VK_EXT_shader_atomic_float2
VK_EXT_fragment_shader_interlock VK_EXT_mesh_shader VK_EXT_depth_range_unrestricted
VK_EXT_image_view_min_lod VK_EXT_shader_image_atomic_int64 VK_EXT_ycbcr_image_arrays
VK_EXT_ycbcr_2plane_444_formats VK_EXT_astc_decode_mode VK_EXT_discard_rectangles
VK_EXT_conservative_rasterization VK_EXT_post_depth_coverage VK_EXT_shader_subgroup_ballot
VK_EXT_shader_subgroup_vote VK_EXT_legacy_dithering VK_EXT_image_sliced_view_of_3d
VK_EXT_depth_bias_control VK_EXT_nested_command_buffer VK_EXT_multisampled_render_to_single_sampled
VK_EXT_frame_boundary VK_EXT_shader_object VK_EXT_shader_tile_image VK_EXT_depth_clamp_zero_one
VK_EXT_image_compression_control VK_EXT_image_compression_control_swapchain VK_EXT_physical_device_drm
VK_EXT_pageable_device_local_memory VK_EXT_pci_bus_info VK_EXT_validation_features
VK_IMG_filter_cubic VK_IMG_format_pvrtc VK_IMG_relaxed_line_rasterization VK_ARM_rasterization_order_attachment_access
VK_ARM_shader_core_builtins VK_ARM_shader_core_properties VK_ARM_scheduling_controls
VK_QCOM_render_pass_transform VK_QCOM_render_pass_store_ops VK_QCOM_rotated_copy_commands
VK_QCOM_fragment_density_map_offset VK_QCOM_image_processing VK_QCOM_image_processing2
VK_QCOM_tile_properties VK_QCOM_multiview_per_view_viewports VK_QCOM_multiview_per_view_render_areas
VK_QCOM_render_pass_shader_resolve VK_QCOM_filter_cubic_weights VK_QCOM_filter_cubic_clamp
VK_QCOM_ycbcr_degamma VK_GOOGLE_display_timing VK_GOOGLE_hlsl_functionality1
VK_GOOGLE_user_type VK_GOOGLE_decorate_string VK_AMD_buffer_marker
""".split()

# Written by hand in guest_vulkan.cpp: dispatchable handles come out of them,
# they own memory maps, they answer from the bridge rather than the host, or
# they pass AHardwareBuffer handles.
CUSTOM = {
    "vkGetInstanceProcAddr", "vkGetDeviceProcAddr", "vkEnumerateInstanceVersion",
    "vkEnumerateInstanceExtensionProperties", "vkEnumerateInstanceLayerProperties",
    "vkEnumerateDeviceExtensionProperties", "vkEnumerateDeviceLayerProperties",
    "vkCreateInstance", "vkDestroyInstance", "vkEnumeratePhysicalDevices",
    "vkCreateDevice", "vkDestroyDevice", "vkGetDeviceQueue", "vkGetDeviceQueue2",
    "vkAllocateCommandBuffers", "vkFreeCommandBuffers", "vkDestroyCommandPool",
    "vkAllocateMemory", "vkFreeMemory", "vkMapMemory", "vkUnmapMemory",
    "vkFlushMappedMemoryRanges", "vkInvalidateMappedMemoryRanges",
    "vkGetAndroidHardwareBufferPropertiesANDROID", "vkGetMemoryAndroidHardwareBufferANDROID",
}

# Calls after which the bridge adjusts what the host answered, or records what
# the guest set up (buffer usages and binds decide which shadow pages the GPU
# may write; a failed multi-bind may have bound some, so binds are recorded
# whatever the result).
_BIND_BUFFERS = ("for (std::uint32_t i = 0; pBindInfos != nullptr && i < bindInfoCount; ++i) "
                 "VkNoteBufferBind(o, pBindInfos[i].buffer, pBindInfos[i].memory, pBindInfos[i].memoryOffset);")
_BIND_IMAGES = ("for (std::uint32_t i = 0; pBindInfos != nullptr && i < bindInfoCount; ++i) "
                "VkNoteImageBind(o, pBindInfos[i].image, pBindInfos[i].memory, pBindInfos[i].memoryOffset, "
                "pBindInfos[i].pNext);")
POST_HOOKS = {
    "vkGetPhysicalDeviceProperties": "VkFixProperties(physicalDevice, pProperties);",
    "vkGetPhysicalDeviceProperties2": "VkFixProperties(physicalDevice, &pProperties->properties);",
    "vkGetPhysicalDeviceProperties2KHR": "VkFixProperties(physicalDevice, &pProperties->properties);",
    "vkCreateBuffer": "VkNoteBuffer(o, r >= 0 ? pBuffer : nullptr, vk_exportable, pCreateInfo);",
    "vkBindBufferMemory": "VkNoteBufferBind(o, buffer, memory, memoryOffset);",
    "vkBindBufferMemory2": _BIND_BUFFERS,
    "vkBindBufferMemory2KHR": _BIND_BUFFERS,
    "vkBindImageMemory": "VkNoteImageBind(o, image, memory, memoryOffset, nullptr);",
    "vkBindImageMemory2": _BIND_IMAGES,
    "vkBindImageMemory2KHR": _BIND_IMAGES,
    "vkQueueBindSparse": "VkNoteSparseBind(o, bindInfoCount, pBindInfo);",
}
# Calls before which the bridge adjusts what the guest asked (the statement may
# declare locals that must outlive the call).
PRE_HOOKS = {
    "vkCreateBuffer": "VkExternalMemoryBufferCreateInfo vk_external{}; "
                      "const bool vk_exportable = VkChainExternalBuffer(o, pCreateInfo, &vk_external);",
    "vkDestroyBuffer": "VkForgetBuffer(o, buffer);",
}
# Shadow-mapped memory (the slow map tier) is pushed before work reaches a queue
# and pulled after the guest waits for it.
BEFORE_QUEUE = {"vkQueueSubmit", "vkQueueSubmit2", "vkQueueSubmit2KHR", "vkQueuePresentKHR",
                "vkQueueBindSparse"}
AFTER_WAIT = {"vkWaitForFences", "vkQueueWaitIdle", "vkDeviceWaitIdle", "vkWaitSemaphores",
              "vkWaitSemaphoresKHR", "vkGetFenceStatus", "vkGetQueryPoolResults",
              "vkGetSemaphoreCounterValue", "vkGetSemaphoreCounterValueKHR", "vkGetEventStatus",
              "vkWaitForPresentKHR"}

SCALAR = {
    "char": 1, "int8_t": 1, "uint8_t": 1, "int16_t": 2, "uint16_t": 2,
    "int32_t": 4, "uint32_t": 4, "float": 4, "int": 4,
    "int64_t": 8, "uint64_t": 8, "double": 8,
}
DISPATCHABLE_FIRST = {"VkInstance": "instance", "VkPhysicalDevice": "instance",
                      "VkDevice": "device", "VkQueue": "device", "VkCommandBuffer": "device"}
RETURNS = {"void", "VkResult", "uint32_t", "VkBool32", "uint64_t", "VkDeviceAddress",
           "VkDeviceSize", "PFN_vkVoidFunction"}


class Unsupported(Exception):
    pass


def api_ok(el) -> bool:
    api = el.get("api")
    return api is None or "vulkan" in api.split(",")


class Decl:
    """One struct member or command parameter."""

    def __init__(self, el):
        type_el = el.find("type")
        name_el = el.find("name")
        self.type = type_el.text
        self.name = name_el.text
        pre = el.text or ""
        post = type_el.tail or ""
        self.const = "const" in pre
        self.ptr = post.count("*")
        self.const_ptr_target = self.const  # const applies to the pointee
        after = name_el.tail or ""
        self.bitfield = after.strip().startswith(":")
        self.dims: list[str] = []
        for match in re.finditer(r"\[(\d+)\]", after):
            self.dims.append(match.group(1))
        enum_el = el.find("enum")
        if enum_el is not None:
            self.dims.append(enum_el.text)
            tail = enum_el.tail or ""
            for match in re.finditer(r"\[(\d+)\]", tail):
                self.dims.append(match.group(1))
        self.len = el.get("len")
        self.altlen = el.get("altlen")
        self.optional = el.get("optional")
        self.values = el.get("values")
        # The member may hold garbage when another member says it is ignored
        # (pImageInfo of a buffer descriptor): never a fault.
        self.noauto = el.get("noautovalidity") == "true"


class Registry:
    def __init__(self, path: str):
        root = ET.parse(path).getroot()
        self.root = root
        self.constants: dict[str, int] = {}
        self.kinds: dict[str, str] = {}
        self.scalar_size: dict[str, int] = dict(SCALAR)
        self.structs: dict[str, dict] = {}
        self.aliases: dict[str, str] = {}
        self.commands: dict[str, dict] = {}
        self.command_alias: dict[str, str] = {}
        self._constants()
        self._types()
        self._commands()

    # ---- parsing ------------------------------------------------------------
    def _constants(self):
        for enums in self.root.findall("enums"):
            if enums.get("name") != "API Constants":
                continue
            for enum in enums.findall("enum"):
                value = enum.get("value")
                if value is None:
                    continue
                try:
                    self.constants[enum.get("name")] = int(value)
                except ValueError:
                    pass
        for name, target in [(e.get("name"), e.get("alias")) for enums in self.root.findall("enums")
                             if enums.get("name") == "API Constants" for e in enums.findall("enum")
                             if e.get("alias")]:
            if target in self.constants:
                self.constants[name] = self.constants[target]

    def _types(self):
        for t in self.root.find("types").findall("type"):
            if not api_ok(t):
                continue
            category = t.get("category")
            name = t.get("name") or (t.find("name").text if t.find("name") is not None else None)
            if name is None:
                continue
            if t.get("alias"):
                self.aliases[name] = t.get("alias")
                continue
            if category == "basetype":
                inner = t.find("type")
                text = "".join(t.itertext())
                if inner is not None and inner.text in SCALAR and "*" not in text:
                    self.kinds[name] = "scalar"
                    self.scalar_size[name] = SCALAR[inner.text]
                elif text.strip().startswith("struct"):
                    self.kinds[name] = "opaque"
                else:
                    self.kinds[name] = "unknown"
            elif category == "bitmask":
                inner = t.find("type").text
                self.kinds[name] = "scalar"
                self.scalar_size[name] = 8 if inner == "VkFlags64" else 4
            elif category == "enum":
                self.kinds[name] = "scalar"
                self.scalar_size[name] = 4
            elif category == "handle":
                macro = t.find("type").text
                self.kinds[name] = "dispatchable" if macro == "VK_DEFINE_HANDLE" else "handle"
            elif category in ("struct", "union"):
                members = [Decl(m) for m in t.findall("member") if api_ok(m)]
                self.structs[name] = {
                    "union": category == "union",
                    "members": members,
                    "extends": (t.get("structextends") or "").split(",") if t.get("structextends") else [],
                    "returnedonly": t.get("returnedonly") == "true",
                }
                self.kinds[name] = category
            elif category == "funcpointer":
                self.kinds[name] = "funcptr"
            elif category is None and name in SCALAR:
                self.kinds[name] = "scalar"
            elif category is None and name == "size_t":
                self.kinds[name] = "size_t"
            elif category is None and name == "void":
                self.kinds[name] = "void"
            elif category is None:
                self.kinds.setdefault(name, "unknown")
        self.kinds["size_t"] = "size_t"
        self.kinds["void"] = "void"
        for name in SCALAR:
            self.kinds[name] = "scalar"

    def _commands(self):
        for c in self.root.find("commands").findall("command"):
            if not api_ok(c):
                continue
            if c.get("alias"):
                self.command_alias[c.get("name")] = c.get("alias")
                continue
            proto = c.find("proto")
            name = proto.find("name").text
            params = [Decl(p) for p in c.findall("param") if api_ok(p)]
            for p in params:
                # `const float blendConstants[4]` is a pointer in a parameter list.
                if p.dims and p.ptr == 0:
                    p.ptr = 1
                    p.len = str(self.dim_count(p))
                    p.dims = []
            self.commands[name] = {"ret": proto.find("type").text, "params": params}

    # ---- type questions -----------------------------------------------------
    def resolve(self, name: str) -> str:
        while name in self.aliases:
            name = self.aliases[name]
        return name

    def kind(self, name: str) -> str:
        return self.kinds.get(self.resolve(name), "unknown")

    def dim_count(self, decl: Decl) -> int:
        count = 1
        for dim in decl.dims:
            count *= int(dim) if dim.isdigit() else self.constants[dim]
        return count

    def layout(self, name: str, memo={}) -> tuple[int, int, bool]:
        """Guest (size, align, same_as_host) of a type used by value."""
        name = self.resolve(name)
        if name in memo:
            return memo[name]
        kind = self.kind(name)
        if kind == "scalar":
            size = self.scalar_size[name]
            result = (size, size, True)
        elif kind == "handle":
            result = (8, 8, True)
        elif kind == "dispatchable" or kind == "size_t" or kind == "funcptr":
            result = (4, 4, False)
        elif kind in ("struct", "union"):
            info = self.structs[name]
            offset = 0
            align = 1
            same = True
            for m in info["members"]:
                if m.bitfield:
                    raise Unsupported(f"{name}.{m.name} is a bitfield")
                size, malign, msame = self.member_layout(m)
                align = max(align, malign)
                same = same and msame
                if info["union"]:
                    offset = max(offset, size)
                else:
                    offset = (offset + malign - 1) // malign * malign + size
            size = (offset + align - 1) // align * align
            result = (size, align, same)
        else:
            raise Unsupported(f"{name} has no guest layout ({kind})")
        memo[name] = result
        return result

    def member_layout(self, m: Decl) -> tuple[int, int, bool]:
        if m.ptr:
            size, align, same = 4, 4, False
        else:
            size, align, same = self.layout(m.type)
        return size * self.dim_count(m), align, same

    def offsets(self, name: str) -> list[int]:
        info = self.structs[self.resolve(name)]
        result = []
        offset = 0
        for m in info["members"]:
            size, align, _ = self.member_layout(m)
            if info["union"]:
                result.append(0)
            else:
                offset = (offset + align - 1) // align * align
                result.append(offset)
                offset += size
        return result

    def same(self, name: str) -> bool:
        return self.layout(name)[2]


def evaluate_depends(expr: str | None, enabled: set[str]) -> bool:
    if not expr:
        return True
    text = expr.replace("::", "__")
    tokens = re.findall(r"[A-Za-z0-9_]+|[(),+]", text)
    out = []
    for token in tokens:
        if token == "+":
            out.append(" and ")
        elif token == ",":
            out.append(" or ")
        elif token in "()":
            out.append(token)
        else:
            name = token.split("__")[0]
            out.append("True" if name in enabled else "False")
    return bool(eval("".join(out)))


class Generator:
    def __init__(self, reg: Registry):
        self.reg = reg
        self.dropped: dict[str, str] = {}
        self.in_structs: set[str] = set()
        self.out_structs: set[str] = set()
        self.types: set[str] = set()
        self.commands: list[str] = []          # every bridged name, aliases included
        self.extensions: list[tuple[str, str]] = []  # (name, instance|device)
        self.command_ext: dict[str, str] = {}
        self._select()

    # ---- support checks -----------------------------------------------------
    def check_member(self, owner: str, m: Decl, for_param=False):
        reg = self.reg
        kind = reg.kind(m.type)
        if m.bitfield:
            raise Unsupported(f"{owner}.{m.name}: bitfield")
        if m.ptr == 0:
            if kind in ("scalar", "handle", "size_t", "dispatchable"):
                return
            if kind in ("struct", "union"):
                self.check_struct(m.type)
                if kind == "union" and not reg.same(m.type):
                    raise Unsupported(f"{owner}.{m.name}: union with pointers")
                return
            raise Unsupported(f"{owner}.{m.name}: by-value {m.type} ({kind})")
        if m.name == "pNext":
            return
        if m.ptr == 2:
            if m.type == "char" and m.len and "null-terminated" in m.len:
                return
            if m.type == "void" and m.name == "ppData":
                return
            if m.type == "AHardwareBuffer" and for_param:
                return
            raise Unsupported(f"{owner}.{m.name}: pointer to pointer")
        if m.type == "char":
            return
        if m.type == "void":
            if m.len or for_param:
                return
            raise Unsupported(f"{owner}.{m.name}: void* without length")
        if m.type in ("ANativeWindow", "AHardwareBuffer"):
            return
        if m.type == "VkAllocationCallbacks":
            if for_param:
                return
            raise Unsupported(f"{owner}.{m.name}: allocation callbacks in a struct")
        if kind in ("scalar", "handle", "size_t", "dispatchable"):
            return
        if kind in ("struct", "union"):
            self.check_struct(m.type)
            if kind == "union" and not reg.same(m.type):
                raise Unsupported(f"{owner}.{m.name}: union with pointers")
            if not reg.same(m.type) and m.len and "," in m.len:
                raise Unsupported(f"{owner}.{m.name}: nested length {m.len}")
            return
        raise Unsupported(f"{owner}.{m.name}: pointer to {m.type} ({kind})")

    def check_struct(self, name: str, seen=None):
        name = self.reg.resolve(name)
        seen = seen or set()
        if name in seen:
            return
        seen.add(name)
        info = self.reg.structs.get(name)
        if info is None:
            raise Unsupported(f"{name}: not a struct")
        self.reg.layout(name)
        for m in info["members"]:
            if self.reg.kind(m.type) in ("struct", "union") and self.reg.resolve(m.type) in seen:
                continue
            self.check_member(name, m)

    def check_command(self, name: str):
        cmd = self.reg.commands[name]
        if cmd["ret"] not in RETURNS:
            raise Unsupported(f"{name}: returns {cmd['ret']}")
        if cmd["ret"] == "PFN_vkVoidFunction" and name not in CUSTOM:
            raise Unsupported(f"{name}: returns a function pointer")
        for p in cmd["params"]:
            if name not in CUSTOM and p.ptr and not p.const and \
                    self.reg.kind(p.type) == "dispatchable":
                raise Unsupported(f"{name}: returns a dispatchable handle")
            if p.ptr == 1 and self.reg.kind(p.type) == "size_t":
                continue
            self.check_member(name, p, for_param=True)

    # ---- selection ----------------------------------------------------------
    def _blocks(self, el, enabled):
        types, commands = [], []
        for req in el.findall("require"):
            if not api_ok(req) or not evaluate_depends(req.get("depends"), enabled):
                continue
            types += [t.get("name") for t in req.findall("type")]
            commands += [c.get("name") for c in req.findall("command")]
        return types, commands

    def _select(self):
        reg = self.reg
        enabled = set(CORE_VERSIONS)
        features = {f.get("name"): f for f in reg.root.findall("feature")}
        extensions = {e.get("name"): e for e in reg.root.find("extensions").findall("extension")}
        wanted = [n for n in EXTENSIONS if n in extensions and
                  "vulkan" in (extensions[n].get("supported") or "").split(",")]
        for n in EXTENSIONS:
            if n not in extensions:
                self.dropped[n] = "not in this registry"
        # Fixed point: an extension whose dependency was dropped goes too.
        candidates = set(wanted)
        while True:
            enabled_now = enabled | candidates
            removed = set()
            for n in sorted(candidates):
                ext = extensions[n]
                if not evaluate_depends(ext.get("depends"), enabled_now):
                    self.dropped[n] = f"depends on {ext.get('depends')}"
                    removed.add(n)
                    continue
                types, commands = self._blocks(ext, enabled_now)
                try:
                    for t in types:
                        if reg.kind(t) in ("struct", "union"):
                            self.check_struct(t)
                    for c in commands:
                        self.check_command(reg.command_alias.get(c, c))
                except Unsupported as error:
                    self.dropped[n] = str(error)
                    removed.add(n)
            if not removed:
                break
            candidates -= removed
        enabled |= candidates

        selected_types: list[str] = []
        selected_commands: list[str] = []
        for v in CORE_VERSIONS:
            types, commands = self._blocks(features[v], enabled)
            selected_types += types
            selected_commands += [(c, v) for c in commands]
        for n in wanted:
            if n not in candidates:
                continue
            types, commands = self._blocks(extensions[n], enabled)
            selected_types += types
            selected_commands += [(c, n) for c in commands]
            self.extensions.append((n, extensions[n].get("type")))

        seen = set()
        for c, origin in selected_commands:
            if c in seen:
                continue
            seen.add(c)
            target = reg.command_alias.get(c, c)
            try:
                self.check_command(target)
            except Unsupported as error:
                print(f"gen_vulkan_thunks: core command {c} skipped: {error}", file=sys.stderr)
                continue
            self.commands.append(c)
            self.command_ext[c] = origin
        self.types = set()
        for t in selected_types:
            if reg.kind(t) not in ("struct", "union"):
                continue
            try:
                self.check_struct(t)
            except Unsupported as error:
                print(f"gen_vulkan_thunks: type {t} skipped: {error}", file=sys.stderr)
                continue
            self.types.add(reg.resolve(t))
        self._closure()

    def _closure(self):
        reg = self.reg
        extenders: dict[str, list[str]] = {}
        for name in self.types:
            for base in reg.structs[name]["extends"]:
                extenders.setdefault(reg.resolve(base), []).append(name)

        def add(start: set[str], target: set[str], follow_pointers: bool):
            stack = list(start)
            while stack:
                name = reg.resolve(stack.pop())
                if name in target or reg.kind(name) not in ("struct", "union") or reg.same(name):
                    continue
                target.add(name)
                for m in reg.structs[name]["members"]:
                    if reg.kind(m.type) in ("struct", "union") and (m.ptr == 0 or follow_pointers):
                        stack.append(m.type)
                stack += extenders.get(name, [])

        in_roots, out_roots = set(), set()
        for c in self.commands:
            for p in reg.commands[reg.command_alias.get(c, c)]["params"]:
                # Guest allocators become host ones by hand (HostAllocator in
                # guest_vulkan.cpp), so no converter is generated for them.
                if p.type == "VkAllocationCallbacks":
                    continue
                if reg.kind(p.type) in ("struct", "union") and p.ptr:
                    in_roots.add(p.type)
                    if not p.const:
                        out_roots.add(p.type)
        add(in_roots, self.in_structs, True)
        add(out_roots, self.out_structs, False)
        # A chained struct the guest hands in can sit in an output chain too.
        for name in list(self.in_structs):
            if reg.structs[name]["returnedonly"]:
                add({name}, self.out_structs, False)

    # ---- emission helpers ---------------------------------------------------
    def stype(self, name: str) -> str | None:
        info = self.reg.structs[name]
        if info["members"] and info["members"][0].name == "sType":
            return info["members"][0].values
        return None

    def count_expr(self, owner: str, m: Decl, loads: dict[str, str], ptrs=frozenset()) -> str:
        """C expression for the element count of pointer member/param m."""
        if not m.len:
            return "1"
        first = m.len.split(",")[0]
        if first == "null-terminated":
            return "1"
        if first.startswith("latexmath"):
            expr = m.altlen
            if expr is None:
                raise Unsupported(f"{owner}.{m.name}: no altlen")
            return re.sub(r"[A-Za-z_][A-Za-z0-9_]*",
                          lambda mo: loads.get(mo.group(0), mo.group(0)), expr)
        if "->" in first:
            base, field = first.split("->")
            return f"({loads[base]} ? {loads[base]}->{field} : 0)"
        if first in loads:
            if first in ptrs:
                return f"({first} != nullptr ? static_cast<std::size_t>(*{first}) : 0)"
            return loads[first]
        if re.fullmatch(r"[A-Za-z0-9_ */()+-]+", first):
            return re.sub(r"[A-Za-z_][A-Za-z0-9_]*",
                          lambda mo: loads.get(mo.group(0), mo.group(0)), first)
        raise Unsupported(f"{owner}.{m.name}: length {m.len}")

    def guest_size(self, name: str) -> int:
        return self.reg.layout(name)[0]

    def elem_size(self, m: Decl) -> str:
        if m.type == "void":
            return "1"
        return f"sizeof({m.type})"

    # ---- struct converters --------------------------------------------------
    def emit_in(self, name: str) -> list[str]:
        reg = self.reg
        info = reg.structs[name]
        offs = reg.offsets(name)
        size = self.guest_size(name)
        lines = [f"static void In_{name}(Cx& c, std::uint32_t g, {name}* h) {{",
                 f"    const std::byte* p = c.G(g, {size});",
                 "    if (p == nullptr) return;"]
        loads = {}
        for m, off in zip(info["members"], offs):
            if m.ptr == 0 and reg.kind(m.type) == "scalar" and not m.dims:
                loads[m.name] = f"static_cast<std::size_t>(Ld<{m.type}>(p + {off}))"
            elif m.ptr == 0 and reg.kind(m.type) == "size_t":
                loads[m.name] = f"static_cast<std::size_t>(Ld<std::uint32_t>(p + {off}))"
        # A struct the implementation fills: only sType, pNext and the buffers
        # the caller lends (with their capacities) are inputs. The rest is
        # garbage until the call, and a garbage dispatchable handle is a fault.
        returned = info["returnedonly"]
        capacities = {m.len.split(",")[0] for m in info["members"] if m.ptr and m.len}
        for m, off in zip(info["members"], offs):
            kind = reg.kind(m.type)
            msize, _, msame = reg.member_layout(m)
            if m.ptr == 0:
                if returned and m.name != "sType" and m.name not in capacities:
                    continue
                if m.name == "objectHandle" and "objectType" in loads:
                    lines.append(f"    h->objectHandle = c.ObjectHandle(Ld<VkObjectType>(p + "
                                 f"{offs[[x.name for x in info['members']].index('objectType')]}), "
                                 f"Ld<std::uint64_t>(p + {off}));")
                elif msame:
                    lines.append(f"    std::memcpy(&h->{m.name}, p + {off}, {msize});")
                elif kind == "size_t":
                    lines.append(f"    h->{m.name} = Ld<std::uint32_t>(p + {off});")
                elif kind == "dispatchable":
                    n = reg.dim_count(m)
                    if m.dims:
                        lines.append(f"    for (int i = 0; i < {n}; ++i) h->{m.name}[i] = "
                                     f"c.Disp<{m.type}>(Ld<std::uint32_t>(p + {off} + 4 * i));")
                    else:
                        lines.append(f"    h->{m.name} = c.Disp<{m.type}>(Ld<std::uint32_t>(p + {off}));")
                else:
                    sub = reg.resolve(m.type)
                    n = reg.dim_count(m)
                    gs = self.guest_size(sub)
                    if m.dims:
                        lines.append(f"    for (int i = 0; i < {n}; ++i) In_{sub}(c, g + {off} + {gs} * i, "
                                     f"reinterpret_cast<{sub}*>(&h->{m.name}[i]));")
                    else:
                        lines.append(f"    In_{sub}(c, g + {off}, reinterpret_cast<{sub}*>(&h->{m.name}));")
                continue
            ga = f"Ld<std::uint32_t>(p + {off})"
            if m.name == "pNext":
                stmt = f"h->pNext = ChainIn(c, {ga});"
            elif m.type == "char" and m.ptr == 2:
                count = self.count_expr(name, m, loads)
                stmt = f"h->{m.name} = c.StrArray({ga}, {count});"
            elif m.type == "char":
                stmt = f"h->{m.name} = c.Str({ga});"
            elif m.type == "ANativeWindow":
                stmt = f"h->{m.name} = static_cast<ANativeWindow*>(VkGuestWindow({ga}));"
            elif m.type == "AHardwareBuffer":
                stmt = f"h->{m.name} = VkGuestHardwareBuffer({ga});"
            elif kind == "dispatchable":
                count = self.count_expr(name, m, loads)
                stmt = f"h->{m.name} = c.DispArray<{m.type}>({ga}, {count});"
            elif kind in ("struct", "union") and not reg.same(m.type):
                sub = reg.resolve(m.type)
                count = self.count_expr(name, m, loads)
                stmt = f"h->{m.name} = c.StructArray<{sub}>({ga}, {count}, {self.guest_size(sub)}, In_{sub});"
            else:
                count = self.count_expr(name, m, loads)
                stmt = (f"h->{m.name} = static_cast<decltype(h->{m.name})>(c.Ptr({ga}, "
                        f"({count}) * {self.elem_size(m)}));")
            if m.noauto and m.name != "pNext":
                lines.append(f"    {{ Loose loose(c); {stmt} }}")
            else:
                lines.append(f"    {stmt}")
        lines.append("}")
        return lines

    def emit_out(self, name: str) -> list[str]:
        reg = self.reg
        info = reg.structs[name]
        offs = reg.offsets(name)
        size = self.guest_size(name)
        lines = [f"static void Out_{name}(Cx& c, const {name}* h, std::uint32_t g) {{",
                 f"    std::byte* p = c.GW(g, {size});",
                 "    if (p == nullptr) return;"]
        for m, off in zip(info["members"], offs):
            kind = reg.kind(m.type)
            msize, _, msame = reg.member_layout(m)
            if m.name in ("sType",):
                continue
            if m.name == "pNext":
                lines.append(f"    ChainOut(c, h->pNext, Ld<std::uint32_t>(p + {off}));")
                continue
            if m.ptr:
                continue
            if msame:
                lines.append(f"    std::memcpy(p + {off}, &h->{m.name}, {msize});")
            elif kind == "size_t":
                lines.append(f"    St<std::uint32_t>(p + {off}, Clamp32(h->{m.name}));")
            elif kind == "dispatchable":
                n = reg.dim_count(m)
                if m.dims:
                    lines.append(f"    for (int i = 0; i < {n}; ++i) St<std::uint32_t>(p + {off} + 4 * i, "
                                 f"c.GuestDisp(h->{m.name}[i]));")
                else:
                    lines.append(f"    St<std::uint32_t>(p + {off}, c.GuestDisp(h->{m.name}));")
            else:
                sub = reg.resolve(m.type)
                gs = self.guest_size(sub)
                if sub not in self.out_structs:
                    raise Unsupported(f"{name}.{m.name}: {sub} has no Out")
                if m.dims:
                    lines.append(f"    for (int i = 0; i < {reg.dim_count(m)}; ++i) Out_{sub}(c, "
                                 f"reinterpret_cast<const {sub}*>(&h->{m.name}[i]), g + {off} + {gs} * i);")
                else:
                    lines.append(f"    Out_{sub}(c, reinterpret_cast<const {sub}*>(&h->{m.name}), g + {off});")
        lines.append("}")
        return lines

    # ---- commands -----------------------------------------------------------
    def arg_words(self, params: list[Decl]) -> list[int]:
        """AAPCS word index of each parameter (r0-r3 = 0-3, then stack)."""
        ncrn, nsaa, words = 0, 0, []
        for p in params:
            wide = p.ptr == 0 and (
                (self.reg.kind(p.type) == "scalar" and self.reg.scalar_size[self.reg.resolve(p.type)] == 8)
                or self.reg.kind(p.type) == "handle")
            if wide:
                if ncrn % 2:
                    ncrn += 1
                if ncrn <= 2:
                    words.append(ncrn)
                    ncrn += 2
                else:
                    ncrn = 4
                    nsaa += nsaa % 2
                    words.append(4 + nsaa)
                    nsaa += 2
            else:
                if ncrn < 4:
                    words.append(ncrn)
                    ncrn += 1
                else:
                    words.append(4 + nsaa)
                    nsaa += 1
        return words

    def emit_command(self, name: str) -> list[str]:
        reg = self.reg
        target = reg.command_alias.get(name, name)
        cmd = reg.commands[target]
        params = cmd["params"]
        words = self.arg_words(params)
        ret = cmd["ret"]
        first = params[0]
        level = DISPATCHABLE_FIRST.get(first.type)
        table = "it" if level == "instance" else "dt"
        fail = {"VkResult": "call.Return(static_cast<std::uint32_t>(VK_ERROR_INITIALIZATION_FAILED));",
                "void": "", "uint32_t": "call.Return(0);", "VkBool32": "call.Return(0);"}.get(
                    ret, "call.ReturnPair(0, 0);")
        lines = [f"static void T_{name}(HleCall& call) {{", "    Cx c(call);",
                 f"    VkObj* o = c.Obj(call.Arg(0));",
                 f"    if (o == nullptr || o->{table} == nullptr || o->{table}->{name} == nullptr) {{",
                 f"        VkMissing(\"{name}\", call.Arg(0));",
                 f"        {fail}" if fail else "", "        return;", "    }",
                 f"    {first.type} {first.name} = reinterpret_cast<{first.type}>(o->host);"]
        lines = [l for l in lines if l != ""]
        loads: dict[str, str] = {}
        outs: list[str] = []
        for p, w in zip(params[1:], words[1:]):
            kind = reg.kind(p.type)
            t = p.type
            if p.ptr == 0:
                if kind == "scalar" and reg.scalar_size[reg.resolve(t)] == 8:
                    if p.name == "objectHandle":
                        lines.append(f"    std::uint64_t objectHandle = c.ObjectHandle(objectType, Arg64(call, {w}));")
                    else:
                        lines.append(f"    {t} {p.name} = static_cast<{t}>(Arg64(call, {w}));")
                elif kind == "handle":
                    lines.append(f"    {t} {p.name} = FromU64<{t}>(Arg64(call, {w}));")
                elif t == "float":
                    lines.append(f"    float {p.name} = std::bit_cast<float>(call.Arg({w}));")
                elif kind == "scalar":
                    lines.append(f"    {t} {p.name} = static_cast<{t}>(call.Arg({w}));")
                elif kind == "size_t":
                    lines.append(f"    std::size_t {p.name} = call.Arg({w});")
                elif kind == "dispatchable":
                    lines.append(f"    {t} {p.name} = c.Disp<{t}>(call.Arg({w}));")
                else:
                    raise Unsupported(f"{name}.{p.name}")
                loads[p.name] = p.name
                continue
            g = f"g_{p.name}"
            lines.append(f"    const std::uint32_t {g} = call.Arg({w});")
            if t == "VkAllocationCallbacks":
                lines.append(f"    const VkAllocationCallbacks* {p.name} = HostAllocator({g});")
                continue
            if t == "char":
                lines.append(f"    const char* {p.name} = c.Str({g});")
                continue
            if kind == "size_t":
                lines.append(f"    std::size_t h_{p.name} = 0;")
                lines.append(f"    std::size_t* {p.name} = nullptr;")
                lines.append(f"    if ({g} != 0) {{ if (const std::byte* q = c.G({g}, 4)) {{ "
                             f"h_{p.name} = Ld<std::uint32_t>(q); {p.name} = &h_{p.name}; }} }}")
                outs.append(f"    if ({p.name} != nullptr) if (std::byte* q = c.GW({g}, 4)) "
                            f"St<std::uint32_t>(q, Clamp32(h_{p.name}));")
                loads[p.name] = p.name
                continue
            count = self.count_expr(name, p, loads, {x.name for x in params if x.ptr})
            const = "const " if p.const else ""
            if kind == "dispatchable":
                lines.append(f"    const {t}* {p.name} = c.DispArray<{t}>({g}, {count});")
            elif kind in ("struct", "union") and not reg.same(t):
                sub = reg.resolve(t)
                gs = self.guest_size(sub)
                lines.append(f"    const std::size_t n_{p.name} = {count};")
                lines.append(f"    {sub}* {p.name} = c.StructArray<{sub}>({g}, n_{p.name}, {gs}, In_{sub});")
                if not p.const:
                    if sub not in self.out_structs:
                        raise Unsupported(f"{name}.{p.name}: {sub} has no Out")
                    out_count = f"n_{p.name}"
                    if p.len and p.len.split(",")[0] in [x.name for x in params if x.ptr]:
                        cp = p.len.split(",")[0]
                        out_count = f"std::min<std::size_t>(n_{p.name}, {cp} ? *{cp} : 0)"
                    outs.append(f"    if ({p.name} != nullptr) for (std::size_t i = 0; i < {out_count}; ++i) "
                                f"Out_{sub}(c, &{p.name}[i], {g} + {gs} * i);")
            else:
                ctype = "void" if t == "void" else t
                lines.append(f"    {const}{ctype}* {p.name} = static_cast<{const}{ctype}*>(c.Ptr({g}, "
                             f"({count}) * {self.elem_size(p)}));")
            loads[p.name] = p.name
        args = ", ".join(p.name for p in params)
        lines.append(f"    if (c.bad) {{ VkFault(\"{name}\"); {fail} return; }}")
        if name in BEFORE_QUEUE:
            lines.append("    VkBeforeQueue(o);")
        if name in PRE_HOOKS:
            lines.append(f"    {PRE_HOOKS[name]}")
        call_expr = f"o->{table}->{name}({args})"
        if ret == "void":
            lines.append(f"    {call_expr};")
            ok = "true"
        else:
            lines.append(f"    const auto r = {call_expr};")
            ok = "r >= 0" if ret == "VkResult" else "true"
        if name in AFTER_WAIT:
            lines.append("    VkAfterWait(o);")
        if name in POST_HOOKS:
            lines.append(f"    {POST_HOOKS[name]}")
        if outs:
            lines.append(f"    if ({ok}) {{")
            lines += ["    " + o for o in outs]
            lines.append("    }")
        if ret == "VkResult":
            lines.append("    call.Return(static_cast<std::uint32_t>(r));")
        elif ret in ("uint32_t", "VkBool32"):
            lines.append("    call.Return(r);")
        elif ret != "void":
            lines.append("    call.ReturnPair(static_cast<std::uint32_t>(r), static_cast<std::uint32_t>(r >> 32));")
        lines.append("}")
        return lines

    def level(self, name: str) -> str:
        cmd = self.reg.commands[self.reg.command_alias.get(name, name)]
        return DISPATCHABLE_FIRST.get(cmd["params"][0].type, "global")

    def stype_values(self) -> dict[str, int]:
        """VkStructureType enumerant -> value, core and extension ones."""
        root = self.reg.root
        values: dict[str, int] = {}
        aliases: dict[str, str] = {}
        for enums in root.findall("enums"):
            if enums.get("name") == "VkStructureType":
                for e in enums.findall("enum"):
                    if e.get("value") is not None:
                        values[e.get("name")] = int(e.get("value"), 0)
                    elif e.get("alias"):
                        aliases[e.get("name")] = e.get("alias")
        blocks = [(f, None) for f in root.findall("feature")]
        blocks += [(x, x.get("number")) for x in root.find("extensions").findall("extension")]
        for block, number in blocks:
            for req in block.findall("require"):
                for e in req.findall("enum"):
                    if e.get("extends") != "VkStructureType":
                        continue
                    name = e.get("name")
                    if e.get("alias"):
                        aliases[name] = e.get("alias")
                    elif e.get("value") is not None:
                        values[name] = int(e.get("value"), 0)
                    elif e.get("offset") is not None:
                        ext = int(e.get("extnumber") or number)
                        value = 1000000000 + (ext - 1) * 1000 + int(e.get("offset"))
                        values[name] = -value if e.get("dir") == "-" else value
        for name, target in aliases.items():
            if target in values:
                values.setdefault(name, values[target])
        return values

    def foreign_structs(self, bridged: set[str]) -> list[tuple[int, str]]:
        """(sType value, "VkStruct (owner)") for every chainable registry
        struct the bridge does not convert: what a guest may chain for an
        extension the bridge does not offer."""
        root = self.reg.root
        owner: dict[str, str] = {}
        blocks = list(root.findall("feature")) + list(root.find("extensions").findall("extension"))
        for block in blocks:
            for req in block.findall("require"):
                for t in req.findall("type"):
                    owner.setdefault(t.get("name"), block.get("name"))
        values = self.stype_values()
        seen_values = {values.get(self.stype(n)) for n in bridged if self.stype(n)}
        result: dict[int, str] = {}
        for name, info in sorted(self.reg.structs.items()):
            enum = self.stype(name)
            if not enum or name in bridged or enum not in values:
                continue
            value = values[enum]
            if value in seen_values or value in result or value < 0:
                continue
            result[value] = f"{name} ({owner.get(name, 'no owner')})"
        return sorted(result.items())

    # ---- files --------------------------------------------------------------
    def host(self) -> str:
        reg = self.reg
        out = ["// Generated by tools/gen_vulkan_thunks.py from vk.xml. Do not edit.", ""]
        convert = sorted(self.in_structs | self.out_structs)
        for name in convert:
            out.append(f"static void In_{name}(Cx& c, std::uint32_t g, {name}* h);")
            if name in self.out_structs:
                out.append(f"static void Out_{name}(Cx& c, const {name}* h, std::uint32_t g);")
        out.append("static void* ChainIn(Cx& c, std::uint32_t g);")
        out.append("static void ChainOut(Cx& c, const void* h, std::uint32_t g);")
        out.append("")
        for name in convert:
            out.append(f"[[maybe_unused]] constexpr std::uint32_t kGs_{name} = {self.guest_size(name)};")
            out.append(f"static_assert(sizeof({name}) >= {self.guest_size(name)}, \"{name}\");")
            info = reg.structs[name]
            for m in info["members"]:
                if m.ptr == 0 and reg.member_layout(m)[2]:
                    out.append(f"static_assert(sizeof({name}::{m.name}) == {reg.member_layout(m)[0]}, "
                               f"\"{name}::{m.name}\");")
        out.append("")
        for name in convert:
            out += self.emit_in(name)
            if name in self.out_structs:
                out += self.emit_out(name)
            out.append("")
        chain = [n for n in convert if self.stype(n)]
        out.append("static void* ChainIn(Cx& c, std::uint32_t g) {")
        out.append("    while (g != 0) {")
        out.append("        if (!c.Step()) return nullptr;")
        out.append("        const std::byte* p = c.G(g, 8);")
        out.append("        if (p == nullptr) return nullptr;")
        out.append("        switch (Ld<VkStructureType>(p)) {")
        for n in chain:
            out.append(f"        case {self.stype(n)}: {{ auto* x = c.Alloc<{n}>(1); "
                       f"In_{n}(c, g, x); return x; }}")
        out.append("        default: VkUnknownSType(Ld<VkStructureType>(p)); break;")
        out.append("        }")
        out.append("        g = Ld<std::uint32_t>(p + 4);")
        out.append("    }")
        out.append("    return nullptr;")
        out.append("}")
        out.append("static void ChainOut(Cx& c, const void* h, std::uint32_t g) {")
        out.append("    while (g != 0 && h != nullptr) {")
        out.append("        const std::byte* p = c.G(g, 8);")
        out.append("        if (p == nullptr) return;")
        out.append("        switch (Ld<VkStructureType>(p)) {")
        for n in chain:
            if n in self.out_structs:
                out.append(f"        case {self.stype(n)}: Out_{n}(c, static_cast<const {n}*>(h), g); return;")
            else:
                out.append(f"        case {self.stype(n)}: h = static_cast<const VkBaseInStructure*>(h)->pNext; break;")
        out.append("        default: break;")
        out.append("        }")
        out.append("        g = Ld<std::uint32_t>(p + 4);")
        out.append("    }")
        out.append("}")
        out.append("")
        # Names for the sTypes ChainIn skips, so a log says what was dropped.
        out.append("static const char* VkStructName(std::uint32_t type) {")
        out.append("    switch (type) {")
        for value, label in self.foreign_structs(set(convert)):
            out.append(f"    case {value}u: return \"{label}\";")
        out.append("    default: return nullptr;")
        out.append("    }")
        out.append("}")
        out.append("")
        # Dispatch tables.
        for level, struct in (("global", "GlobalTable"), ("instance", "InstanceTable"),
                              ("device", "DeviceTable")):
            out.append(f"struct {struct} {{")
            for c in self.commands:
                if self.level(c) == level or (level == "instance" and c == "vkGetDeviceProcAddr"):
                    out.append(f"    PFN_{c} {c} = nullptr;")
            out.append("};")
        out.append("static void LoadGlobalTable(PFN_vkGetInstanceProcAddr gipa, GlobalTable* t) {")
        for c in self.commands:
            if self.level(c) == "global":
                out.append(f"    t->{c} = reinterpret_cast<PFN_{c}>(gipa(nullptr, \"{c}\"));")
        out.append("}")
        out.append("static void LoadInstanceTable(PFN_vkGetInstanceProcAddr gipa, VkInstance i, InstanceTable* t) {")
        for c in self.commands:
            if self.level(c) == "instance" or c == "vkGetDeviceProcAddr":
                out.append(f"    t->{c} = reinterpret_cast<PFN_{c}>(gipa(i, \"{c}\"));")
        out.append("}")
        out.append("static void LoadDeviceTable(PFN_vkGetDeviceProcAddr gdpa, VkDevice d, DeviceTable* t) {")
        for c in self.commands:
            if self.level(c) == "device":
                out.append(f"    t->{c} = reinterpret_cast<PFN_{c}>(gdpa(d, \"{c}\"));")
        out.append("}")
        out.append("")
        for c in self.commands:
            if c in CUSTOM or self.level(c) == "global":
                continue
            out += self.emit_command(c)
        out.append("")
        out.append("// AAPCS argument word of each parameter of the hand-written commands.")
        out.append("namespace vkarg {")
        for c in self.commands:
            if c not in CUSTOM:
                continue
            params = reg.commands[reg.command_alias.get(c, c)]["params"]
            for p, w in zip(params, self.arg_words(params)):
                out.append(f"constexpr int {c}_{p.name} = {w};")
        out.append("}  // namespace vkarg")
        out.append("")
        out.append("// Every bridged entry point: name, level (0 global, 1 instance, 2 device),")
        out.append("// generated thunk (nullptr: written by hand in guest_vulkan.cpp).")
        out.append("struct VkCommandInfo { const char* name; int level; void (*thunk)(HleCall&); };")
        out.append("static const VkCommandInfo kVkCommands[] = {")
        levels = {"global": 0, "instance": 1, "device": 2}
        for c in self.commands:
            thunk = "nullptr" if (c in CUSTOM or self.level(c) == "global") else f"T_{c}"
            out.append(f"    {{\"{c}\", {levels[self.level(c)]}, {thunk}}},")
        out.append("};")
        out.append("")
        out.append("// Extensions the bridge converts: name, 1 for instance, 2 for device.")
        out.append("struct VkExtensionInfo { const char* name; int level; };")
        out.append("static const VkExtensionInfo kVkExtensions[] = {")
        for n, kind in self.extensions:
            out.append(f"    {{\"{n}\", {1 if kind == 'instance' else 2}}},")
        out.append("};")
        out.append("")
        # Instance-level / device-level lookups by name, for the hand-written
        # ProcAddr answers.
        out.append("static void* InstanceTableEntry(const InstanceTable* t, const char* n) {")
        for c in self.commands:
            if self.level(c) == "instance" or c == "vkGetDeviceProcAddr":
                out.append(f"    if (std::strcmp(n, \"{c}\") == 0) return reinterpret_cast<void*>(t->{c});")
        out.append("    return nullptr;")
        out.append("}")
        out.append("static void* DeviceTableEntry(const DeviceTable* t, const char* n) {")
        for c in self.commands:
            if self.level(c) == "device":
                out.append(f"    if (std::strcmp(n, \"{c}\") == 0) return reinterpret_cast<void*>(t->{c});")
        out.append("    return nullptr;")
        out.append("}")
        return "\n".join(out) + "\n"

    def check(self) -> str:
        reg = self.reg
        out = ["// Generated by tools/gen_vulkan_thunks.py. Guest layout check: compiled",
               "// for ARMv7 only; a failure means the generator's layout model is wrong.",
               "#include <stddef.h>", "#define VK_USE_PLATFORM_ANDROID_KHR 1",
               "#include <vulkan/vulkan.h>", ""]
        for name in sorted(self.in_structs | self.out_structs):
            out.append(f"_Static_assert(sizeof({name}) == {self.guest_size(name)}, \"{name}\");")
            for m, off in zip(reg.structs[name]["members"], reg.offsets(name)):
                out.append(f"_Static_assert(offsetof({name}, {m.name}) == {off}, \"{name}.{m.name}\");")
        return "\n".join(out) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--registry", required=True)
    parser.add_argument("--host", required=True)
    parser.add_argument("--check", required=True)
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    reg = Registry(args.registry)
    gen = Generator(reg)
    host = gen.host()
    check = gen.check()
    with open(args.host, "w") as f:
        f.write(host)
    with open(args.check, "w") as f:
        f.write(check)
    if args.verbose:
        for n, why in sorted(gen.dropped.items()):
            print(f"gen_vulkan_thunks: {n} not bridged: {why}", file=sys.stderr)
        print(f"gen_vulkan_thunks: {len(gen.commands)} commands, {len(gen.extensions)} extensions, "
              f"{len(gen.in_structs | gen.out_structs)} converted structs", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())

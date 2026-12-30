#!/usr/bin/env python3
# Modified for Throwback32: the libGLESv2 shim also exports the libGLESv3 stub's ES 3.x names; libGLESv3, libmediandk and libcamera2ndk shims; string-valued objects (AMEDIAFORMAT_KEY_*) hold their real strings; NEWER_FUNCTIONS adds named calls past API 24 that the HLE registry implements, and platform exports no NDK stub lists (libaaudio's MMAP policy). Every media key of the newest NDK (API 35), with its AOSP string, is exported (NEWER_OBJECTS): a guest that reads the phone's API level reads a newer key's pointer without a check.
# Also: the AHardwareBuffer calls of API 29 and 31, AImage_getHardwareBuffer and eglGetNativeClientBufferANDROID join NEWER_FUNCTIONS; the build also makes a libnativewindow shim from the API-33 stub.
# Also: with --gl, the libGLESv2 and libGLESv3 shims export every ES 2+ extension command gl.xml lists (GL_EXTENSION_EXPORTS), as the device's libGLESv2 does.
# Also: NEWER_FUNCTIONS up to API 35, TRAP_NAMES, and --newer, which writes the inputs of runtime/guest/newer.c's library: a trampoline for every other call up to the newest NDK, and the export list. SHIM_NEEDED gives the GL and libandroid shims the dependencies the phone's libraries have.
"""Generates the guest platform shim libraries.

A 32-bit game links against the Android platform libraries (libEGL, libGLESv2,
libandroid, liblog, libOpenSLES, ...). The container does not run the device's
real implementations of those APIs: it implements them on the host side, in the
HLE registry. The guest still has to *load* something called libEGL.so, and the
linker still has to resolve every symbol the game imports.

So each shim library exports exactly the API surface of its Android 7 (API 24)
counterpart and contains one tiny trampoline per symbol:

    name:
        adr r12, 1f      @ address of the symbol name
        svc #0xFFFE      @ "dispatch the HLE function named in r12"
        bx lr
    1:  .asciz "name"

Nothing is hard-coded per game: the symbol list comes from the NDK's own API-24
stub library for that platform library, which is the same list a real device
exposes. A name the container does not implement yet resolves and returns zero,
and logs itself once. The two additions are NEWER_FUNCTIONS, calls past API 24
that the container implements, and NEWER_OBJECTS, the media keys up to the
newest NDK: a guest reading the phone's API level uses both.

Every other call past API 24 only refuses, so it must not be found by an
application that asks first (dlsym, a weak import): that one has a path for
older phones. A library that imports such a call strongly cannot load without
it. The call is therefore exported under a hidden name (hide()) by the library
runtime/guest/newer.c builds (--newer), and src/kernel/refused_imports.cpp
points the strong imports there. HIDDEN_LIBRARIES are whole libraries like that.

Exported objects (the SL_IID_* interface identifiers) become pointers to a
unique descriptor: a magic word, a pointer to the symbol's own name, and two
spare words. A non-null token whose identity is the only thing that matters on
a device becomes something the container can name, which is how OpenSL ES
interface lookups are answered without a table of load-address-dependent
values.

Usage:
  gen_platform_shims.py --ndk <ndk> --out <dir> [--api 24] [library ...]
  gen_platform_shims.py --ndk <ndk> --out <dir> --newer <sysroot lib dir> <file ...>
"""

from __future__ import annotations

import argparse
import os
import struct
import subprocess
import sys

SHT_DYNSYM = 11
STB_GLOBAL = 1
STB_WEAK = 2
STB_GNU_UNIQUE = 10
STT_OBJECT = 1
STT_FUNC = 2
STT_GNU_IFUNC = 10
STT_TLS = 6

# What the phone's own library depends on, as far as those are served. A lookup
# goes through a library's dependencies, so a library that calls
# eglGetProcAddress and names only libGLESv2.so (Kodi's screensavers) loads on
# a phone. AOSP opengl/libs/Android.mk and native/android/Android.mk of 7.1.2;
# the same in the Android.bp files of 14.
SHIM_NEEDED = {
    "libGLESv1_CM": ["libEGL", "liblog"],
    "libGLESv2": ["libEGL", "liblog"],
    "libGLESv3": ["libEGL", "liblog"],
    "libEGL": ["liblog"],
    "libandroid": ["liblog", "libEGL", "libGLESv2"],
}

# Libraries every Android 7 armeabi-v7a device exposes that games actually link
# against. The list is deliberately the platform's, not any one game's.
DEFAULT_LIBRARIES = [
    "libEGL",
    "libGLESv1_CM",
    "libGLESv2",
    "libGLESv3",
    "libandroid",
    "libjnigraphics",
    "liblog",
    "libmediandk",
    "libOpenSLES",
    # Godot links it for its camera feeds; without the library its engine
    # library does not load at all.
    "libcamera2ndk",
]

# On a device /system/lib/libGLESv2.so is the whole GLES driver entry point and
# exports the ES 3.x calls as well; the NDK splits those into a libGLESv3 stub
# so apps cannot link them by accident. A game that loads its GL calls with
# dlopen("libGLESv2.so") + dlsym (Ogre's gles3w, for one) gets null for every
# ES 3 name unless the shim carries both lists.
EXTRA_SYMBOL_SOURCES = {
    "libGLESv2": ["libGLESv3"],
    # libGLESv3.so is the same driver entry point under the ES 3 name (a game
    # whose libraries list it in DT_NEEDED, Unity's own plugins for one).
    "libGLESv3": ["libGLESv2"],
}

# A device's /system/lib/libGLESv2.so (and libGLESv3.so, the same library) also
# exports every ES 2+ extension command of the Khronos registry. Android's
# loader has an entry for each, which reaches the driver or a stub that returns
# 0. The NDK stubs leave them out. A game that loads its GL calls with dlopen +
# dlsym gets null for each one, and then calls that null when the extension
# string offers the extension. Ogre 1.11's gles3w does exactly this: it calls
# glLabelObjectEXT after GL_EXT_debug_label and jumps to address 0. With --gl,
# these shims export the gl.xml list (read the same way gen_gles_thunks.py
# reads it). A name the container does not serve dispatches to the GL error
# stub and returns 0, like the device's stub.
GL_EXTENSION_EXPORTS = {"libGLESv2", "libGLESv3"}


def gles2_extension_commands(gl_xml: str) -> list[str]:
    from gen_gles_thunks import gl_sets, load

    root, _ = load(gl_xml)
    core, ext_apis, _ = gl_sets(root)
    return sorted(name for name, apis in ext_apis.items()
                  if "gles2" in apis and name not in core["gles2"])


# Exported objects that are `const char *` on a device: the media format and
# codec keys. A guest that compares a key or logs it reads a string, so these
# hold the platform's own values (AOSP frameworks/av media/ndk NdkMediaFormat.cpp
# and NdkMediaCodec.cpp, the same as MediaFormat's Java KEY_* constants) instead
# of a descriptor. The list is every key the API 35 stub declares.
STRING_OBJECTS = {
    "AMEDIACODEC_KEY_HDR10_PLUS_INFO": "hdr10-plus-info",
    "AMEDIACODEC_KEY_LOW_LATENCY": "low-latency",
    "AMEDIACODEC_KEY_OFFSET_TIME": "time-offset-us",
    "AMEDIACODEC_KEY_REQUEST_SYNC_FRAME": "request-sync",
    "AMEDIACODEC_KEY_SUSPEND": "drop-input-frames",
    "AMEDIACODEC_KEY_SUSPEND_TIME": "drop-start-time-us",
    "AMEDIACODEC_KEY_VIDEO_BITRATE": "video-bitrate",
    "AMEDIAFORMAT_KEY_AAC_DRC_ATTENUATION_FACTOR": "aac-drc-cut-level",
    "AMEDIAFORMAT_KEY_AAC_DRC_BOOST_FACTOR": "aac-drc-boost-level",
    "AMEDIAFORMAT_KEY_AAC_DRC_HEAVY_COMPRESSION": "aac-drc-heavy-compression",
    "AMEDIAFORMAT_KEY_AAC_DRC_TARGET_REFERENCE_LEVEL": "aac-target-ref-level",
    "AMEDIAFORMAT_KEY_AAC_ENCODED_TARGET_LEVEL": "aac-encoded-target-level",
    "AMEDIAFORMAT_KEY_AAC_MAX_OUTPUT_CHANNEL_COUNT": "aac-max-output-channel_count",
    "AMEDIAFORMAT_KEY_AAC_PROFILE": "aac-profile",
    "AMEDIAFORMAT_KEY_AAC_SBR_MODE": "aac-sbr-mode",
    "AMEDIAFORMAT_KEY_ALBUM": "album",
    "AMEDIAFORMAT_KEY_ALBUMART": "albumart",
    "AMEDIAFORMAT_KEY_ALBUMARTIST": "albumartist",
    "AMEDIAFORMAT_KEY_ALLOW_FRAME_DROP": "allow-frame-drop",
    "AMEDIAFORMAT_KEY_ARTIST": "artist",
    "AMEDIAFORMAT_KEY_AUDIO_PRESENTATION_INFO": "audio-presentation-info",
    "AMEDIAFORMAT_KEY_AUDIO_SESSION_ID": "audio-session-id",
    "AMEDIAFORMAT_KEY_AUTHOR": "author",
    "AMEDIAFORMAT_KEY_BITRATE_MODE": "bitrate-mode",
    "AMEDIAFORMAT_KEY_BITS_PER_SAMPLE": "bits-per-sample",
    "AMEDIAFORMAT_KEY_BIT_RATE": "bitrate",
    "AMEDIAFORMAT_KEY_CAPTURE_RATE": "capture-rate",
    "AMEDIAFORMAT_KEY_CDTRACKNUMBER": "cdtracknum",
    "AMEDIAFORMAT_KEY_CHANNEL_COUNT": "channel-count",
    "AMEDIAFORMAT_KEY_CHANNEL_MASK": "channel-mask",
    "AMEDIAFORMAT_KEY_COLOR_FORMAT": "color-format",
    "AMEDIAFORMAT_KEY_COLOR_RANGE": "color-range",
    "AMEDIAFORMAT_KEY_COLOR_STANDARD": "color-standard",
    "AMEDIAFORMAT_KEY_COLOR_TRANSFER": "color-transfer",
    "AMEDIAFORMAT_KEY_COMPILATION": "compilation",
    "AMEDIAFORMAT_KEY_COMPLEXITY": "complexity",
    "AMEDIAFORMAT_KEY_COMPOSER": "composer",
    "AMEDIAFORMAT_KEY_CREATE_INPUT_SURFACE_SUSPENDED": "create-input-buffers-suspended",
    "AMEDIAFORMAT_KEY_CRYPTO_DEFAULT_IV_SIZE": "crypto-default-iv-size",
    "AMEDIAFORMAT_KEY_CRYPTO_ENCRYPTED_BYTE_BLOCK": "crypto-encrypted-byte-block",
    "AMEDIAFORMAT_KEY_CRYPTO_ENCRYPTED_SIZES": "crypto-encrypted-sizes",
    "AMEDIAFORMAT_KEY_CRYPTO_IV": "crypto-iv",
    "AMEDIAFORMAT_KEY_CRYPTO_KEY": "crypto-key",
    "AMEDIAFORMAT_KEY_CRYPTO_MODE": "crypto-mode",
    "AMEDIAFORMAT_KEY_CRYPTO_PLAIN_SIZES": "crypto-plain-sizes",
    "AMEDIAFORMAT_KEY_CRYPTO_SKIP_BYTE_BLOCK": "crypto-skip-byte-block",
    "AMEDIAFORMAT_KEY_CSD": "csd",
    "AMEDIAFORMAT_KEY_CSD_0": "csd-0",
    "AMEDIAFORMAT_KEY_CSD_1": "csd-1",
    "AMEDIAFORMAT_KEY_CSD_2": "csd-2",
    "AMEDIAFORMAT_KEY_CSD_AVC": "csd-avc",
    "AMEDIAFORMAT_KEY_CSD_HEVC": "csd-hevc",
    "AMEDIAFORMAT_KEY_D263": "d263",
    "AMEDIAFORMAT_KEY_DATE": "date",
    "AMEDIAFORMAT_KEY_DISCNUMBER": "discnum",
    "AMEDIAFORMAT_KEY_DISPLAY_CROP": "crop",
    "AMEDIAFORMAT_KEY_DISPLAY_HEIGHT": "display-height",
    "AMEDIAFORMAT_KEY_DISPLAY_WIDTH": "display-width",
    "AMEDIAFORMAT_KEY_DURATION": "durationUs",
    "AMEDIAFORMAT_KEY_ENCODER_DELAY": "encoder-delay",
    "AMEDIAFORMAT_KEY_ENCODER_PADDING": "encoder-padding",
    "AMEDIAFORMAT_KEY_ESDS": "esds",
    "AMEDIAFORMAT_KEY_EXIF_OFFSET": "exif-offset",
    "AMEDIAFORMAT_KEY_EXIF_SIZE": "exif-size",
    "AMEDIAFORMAT_KEY_FLAC_COMPRESSION_LEVEL": "flac-compression-level",
    "AMEDIAFORMAT_KEY_FRAME_COUNT": "frame-count",
    "AMEDIAFORMAT_KEY_FRAME_RATE": "frame-rate",
    "AMEDIAFORMAT_KEY_GENRE": "genre",
    "AMEDIAFORMAT_KEY_GRID_COLUMNS": "grid-cols",
    "AMEDIAFORMAT_KEY_GRID_ROWS": "grid-rows",
    "AMEDIAFORMAT_KEY_HAPTIC_CHANNEL_COUNT": "haptic-channel-count",
    "AMEDIAFORMAT_KEY_HDR10_PLUS_INFO": "hdr10-plus-info",
    "AMEDIAFORMAT_KEY_HDR_STATIC_INFO": "hdr-static-info",
    "AMEDIAFORMAT_KEY_HEIGHT": "height",
    "AMEDIAFORMAT_KEY_ICC_PROFILE": "icc-profile",
    "AMEDIAFORMAT_KEY_INTRA_REFRESH_PERIOD": "intra-refresh-period",
    "AMEDIAFORMAT_KEY_IS_ADTS": "is-adts",
    "AMEDIAFORMAT_KEY_IS_AUTOSELECT": "is-autoselect",
    "AMEDIAFORMAT_KEY_IS_DEFAULT": "is-default",
    "AMEDIAFORMAT_KEY_IS_FORCED_SUBTITLE": "is-forced-subtitle",
    "AMEDIAFORMAT_KEY_IS_SYNC_FRAME": "is-sync-frame",
    "AMEDIAFORMAT_KEY_I_FRAME_INTERVAL": "i-frame-interval",
    "AMEDIAFORMAT_KEY_LANGUAGE": "language",
    "AMEDIAFORMAT_KEY_LAST_SAMPLE_INDEX_IN_CHUNK": "last-sample-index-in-chunk",
    "AMEDIAFORMAT_KEY_LATENCY": "latency",
    "AMEDIAFORMAT_KEY_LEVEL": "level",
    "AMEDIAFORMAT_KEY_LOCATION": "location",
    "AMEDIAFORMAT_KEY_LOOP": "loop",
    "AMEDIAFORMAT_KEY_LOW_LATENCY": "low-latency",
    "AMEDIAFORMAT_KEY_LYRICIST": "lyricist",
    "AMEDIAFORMAT_KEY_MANUFACTURER": "manufacturer",
    "AMEDIAFORMAT_KEY_MAX_BIT_RATE": "max-bitrate",
    "AMEDIAFORMAT_KEY_MAX_B_FRAMES": "max-bframes",
    "AMEDIAFORMAT_KEY_MAX_FPS_TO_ENCODER": "max-fps-to-encoder",
    "AMEDIAFORMAT_KEY_MAX_HEIGHT": "max-height",
    "AMEDIAFORMAT_KEY_MAX_INPUT_SIZE": "max-input-size",
    "AMEDIAFORMAT_KEY_MAX_PTS_GAP_TO_ENCODER": "max-pts-gap-to-encoder",
    "AMEDIAFORMAT_KEY_MAX_WIDTH": "max-width",
    "AMEDIAFORMAT_KEY_MIME": "mime",
    "AMEDIAFORMAT_KEY_MPEG2_STREAM_HEADER": "mpeg2-stream-header",
    "AMEDIAFORMAT_KEY_MPEGH_COMPATIBLE_SETS": "mpegh-compatible-sets",
    "AMEDIAFORMAT_KEY_MPEGH_PROFILE_LEVEL_INDICATION": "mpegh-profile-level-indication",
    "AMEDIAFORMAT_KEY_MPEGH_REFERENCE_CHANNEL_LAYOUT": "mpegh-reference-channel-layout",
    "AMEDIAFORMAT_KEY_MPEG_USER_DATA": "mpeg-user-data",
    "AMEDIAFORMAT_KEY_OPERATING_RATE": "operating-rate",
    "AMEDIAFORMAT_KEY_PCM_BIG_ENDIAN": "pcm-big-endian",
    "AMEDIAFORMAT_KEY_PCM_ENCODING": "pcm-encoding",
    "AMEDIAFORMAT_KEY_PRIORITY": "priority",
    "AMEDIAFORMAT_KEY_PROFILE": "profile",
    "AMEDIAFORMAT_KEY_PSSH": "pssh",
    "AMEDIAFORMAT_KEY_PUSH_BLANK_BUFFERS_ON_STOP": "push-blank-buffers-on-shutdown",
    "AMEDIAFORMAT_KEY_REPEAT_PREVIOUS_FRAME_AFTER": "repeat-previous-frame-after",
    "AMEDIAFORMAT_KEY_ROTATION": "rotation-degrees",
    "AMEDIAFORMAT_KEY_SAMPLE_FILE_OFFSET": "sample-file-offset",
    "AMEDIAFORMAT_KEY_SAMPLE_RATE": "sample-rate",
    "AMEDIAFORMAT_KEY_SAMPLE_TIME_BEFORE_APPEND": "sample-time-before-append",
    "AMEDIAFORMAT_KEY_SAR_HEIGHT": "sar-height",
    "AMEDIAFORMAT_KEY_SAR_WIDTH": "sar-width",
    "AMEDIAFORMAT_KEY_SEI": "sei",
    "AMEDIAFORMAT_KEY_SLICE_HEIGHT": "slice-height",
    "AMEDIAFORMAT_KEY_SLOW_MOTION_MARKERS": "slow-motion-markers",
    "AMEDIAFORMAT_KEY_STRIDE": "stride",
    "AMEDIAFORMAT_KEY_TARGET_TIME": "target-time",
    "AMEDIAFORMAT_KEY_TEMPORAL_LAYERING": "ts-schema",
    "AMEDIAFORMAT_KEY_TEMPORAL_LAYER_COUNT": "temporal-layer-count",
    "AMEDIAFORMAT_KEY_TEMPORAL_LAYER_ID": "temporal-layer-id",
    "AMEDIAFORMAT_KEY_TEXT_FORMAT_DATA": "text-format-data",
    "AMEDIAFORMAT_KEY_THUMBNAIL_CSD_AV1C": "thumbnail-csd-av1c",
    "AMEDIAFORMAT_KEY_THUMBNAIL_CSD_HEVC": "thumbnail-csd-hevc",
    "AMEDIAFORMAT_KEY_THUMBNAIL_HEIGHT": "thumbnail-height",
    "AMEDIAFORMAT_KEY_THUMBNAIL_TIME": "thumbnail-time",
    "AMEDIAFORMAT_KEY_THUMBNAIL_WIDTH": "thumbnail-width",
    "AMEDIAFORMAT_KEY_TILE_HEIGHT": "tile-height",
    "AMEDIAFORMAT_KEY_TILE_WIDTH": "tile-width",
    "AMEDIAFORMAT_KEY_TIME_US": "timeUs",
    "AMEDIAFORMAT_KEY_TITLE": "title",
    "AMEDIAFORMAT_KEY_TRACK_ID": "track-id",
    "AMEDIAFORMAT_KEY_TRACK_INDEX": "track-index",
    "AMEDIAFORMAT_KEY_VALID_SAMPLES": "valid-samples",
    "AMEDIAFORMAT_KEY_WIDTH": "width",
    "AMEDIAFORMAT_KEY_XMP_OFFSET": "xmp-offset",
    "AMEDIAFORMAT_KEY_XMP_SIZE": "xmp-size",
    "AMEDIAFORMAT_KEY_YEAR": "year",
}

# Objects newer than the shims' API level. A guest reads the phone's own API
# level and then a newer key straight through its GOT, with no null check:
# Unity's video player in Shadow Fight 3 reads AMEDIAFORMAT_KEY_ROTATION (API
# 28) right after AMediaExtractor_setDataSourceFd, and a missing key is a
# load from address 0.
NEWER_OBJECTS = {
    "libmediandk": sorted(STRING_OBJECTS),
}

# Calls newer than the shims' API level that the container implements in the
# HLE registry. The guest reads the phone's own API level, so an app that checks
# it (or whose floor is past API 24) calls these directly; left out, the linker
# binds a weak import to null and the call jumps to address 0. Firefox's
# shared memory calls ASharedMemory_create with no check at all (its floor is
# API 26). Only names with a registry entry belong here: an unimplemented name
# would answer 0, which for most of these means success.
NEWER_FUNCTIONS = {
    "libandroid": [
        "AConfiguration_getScreenRound",
        "ATrace_beginAsyncSection",
        "ATrace_endAsyncSection",
        "ATrace_setCounter",
        # API 26
        "ASensorManager_getInstanceForPackage",
        "ASharedMemory_create",
        "ASharedMemory_getSize",
        "ASharedMemory_setProt",
        "AHardwareBuffer_allocate",
        "AHardwareBuffer_acquire",
        "AHardwareBuffer_release",
        "AHardwareBuffer_describe",
        "AHardwareBuffer_lock",
        "AHardwareBuffer_unlock",
        "AHardwareBuffer_sendHandleToUnixSocket",
        "AHardwareBuffer_recvHandleFromUnixSocket",
        "ANativeWindow_setBuffersTransform",
        "ANativeWindow_toSurface",
        # API 29
        "AChoreographer_postFrameCallback64",
        "AChoreographer_postFrameCallbackDelayed64",
        "ASystemFontIterator_open",
        "ASystemFontIterator_next",
        "ASystemFontIterator_close",
        "AFont_close",
        "AFont_getFontFilePath",
        "android_res_nquery",
        "AHardwareBuffer_isSupported",
        "AHardwareBuffer_lockAndGetInfo",
        "AHardwareBuffer_lockPlanes",
        # API 30
        "AChoreographer_registerRefreshRateCallback",
        "AChoreographer_unregisterRefreshRateCallback",
        "ANativeWindow_setFrameRate",
        # API 31
        "ANativeWindow_setFrameRateWithChangeStrategy",
        "AHardwareBuffer_getId",
        "AHardwareBuffer_fromHardwareBuffer",
        "AHardwareBuffer_toHardwareBuffer",
        "ANativeWindow_fromSurfaceTexture",
        "ASharedMemory_dupFromJava",
        # API 28
        "ASurfaceTexture_acquireANativeWindow",
        "ASurfaceTexture_attachToGLContext",
        "ASurfaceTexture_detachFromGLContext",
        "ASurfaceTexture_fromSurfaceTexture",
        "ASurfaceTexture_getTimestamp",
        "ASurfaceTexture_getTransformMatrix",
        "ASurfaceTexture_release",
        "ASurfaceTexture_updateTexImage",
        # API 29
        "ASensor_getHandle",
        "AMotionEvent_getClassification",
        # API 30
        "AThermal_acquireManager",
        "AThermal_getCurrentThermalStatus",
        "AThermal_registerThermalStatusListener",
        "AThermal_releaseManager",
        "AThermal_unregisterThermalStatusListener",
        # API 31
        "AThermal_getThermalHeadroom",
        "APermissionManager_checkPermission",
        "android_getprocdns",
        "android_getprocnetwork",
        "android_setprocdns",
        # API 33
        "AMotionEvent_getActionButton",
        "ASensorEventQueue_registerSensor",
        "android_tag_socket",
        "android_tag_socket_with_uid",
        "android_untag_socket",
        "APerformanceHint_getManager",
        "APerformanceHint_createSession",
        "APerformanceHint_closeSession",
        "APerformanceHint_updateTargetWorkDuration",
        "APerformanceHint_reportActualWorkDuration",
        "AChoreographer_postVsyncCallback",
        "AChoreographerFrameCallbackData_getFrameTimeNanos",
        "AChoreographerFrameCallbackData_getFrameTimelinesLength",
        "AChoreographerFrameCallbackData_getPreferredFrameTimelineIndex",
        "AChoreographerFrameCallbackData_getFrameTimelineVsyncId",
        "AChoreographerFrameCallbackData_getFrameTimelineExpectedPresentationTimeNanos",
        "AChoreographerFrameCallbackData_getFrameTimelineDeadlineNanos",
    ],
    "libmediandk": [
        # API 26
        "AImage_getHardwareBuffer",
        "AImageReader_newWithUsage",
        "AImageReader_setBufferRemovedListener",
        "AImage_deleteAsync",
        # API 28
        "AMediaDataSource_new",
        "AMediaDataSource_delete",
        "AMediaDataSource_setUserdata",
        "AMediaDataSource_setReadAt",
        "AMediaDataSource_setGetSize",
        "AMediaDataSource_setClose",
        "AMediaExtractor_setDataSourceCustom",
        # API 29
        "AMediaDrm_setOnExpirationUpdateListener",
        "AMediaDrm_setOnKeysChangeListener",
        "AMediaDrm_getKeyRequestWithDefaultUrlAndType",
    ],
    "libEGL": [
        # API 26
        "eglGetNativeClientBufferANDROID",
        # EGL 1.5, API 29
        "eglClientWaitSync",
        "eglCreateImage",
        "eglCreatePlatformPixmapSurface",
        "eglCreatePlatformWindowSurface",
        "eglCreateSync",
        "eglDestroyImage",
        "eglDestroySync",
        "eglGetPlatformDisplay",
        "eglGetSyncAttrib",
        "eglWaitSync",
    ],
    "liblog": [
        # API 30
        "__android_log_call_aborter",
        "__android_log_default_aborter",
        "__android_log_get_minimum_priority",
        "__android_log_logd_logger",
        "__android_log_set_aborter",
        "__android_log_set_default_tag",
        "__android_log_set_logger",
        "__android_log_set_minimum_priority",
        "__android_log_stderr_logger",
        "__android_log_write_log_message",
    ],
    "libnativewindow": [
        # API 34
        "ANativeWindow_getBuffersDefaultDataSpace",
    ],
    # Platform exports since API 26 that no NDK stub lists before API 36 (AOSP
    # libaaudio.map.txt, android-8.0.0_r1): Qt looks them up by name.
    "libaaudio": [
        "AAudio_getMMapPolicy",
        "AAudio_setMMapPolicy",
    ],
}


# Libraries nothing stands behind: each is built as _ib<...>.so with every name
# hidden, like the refusing calls in c.so. Only src/kernel/refused_imports.cpp
# leads an application there, from a library that cannot load without it.
HIDDEN_LIBRARIES = ("libOpenMAXAL", "libamidi", "libbinder_ndk", "libneuralnetworks")
# Android 4's private libraries, which runtime/guest/oldmedia.cpp stands in for
# under the same kind of name.
OLD_LIBRARIES = ("libstagefright", "libutils", "libui")

# libGLESv1_CM's array calls with an explicit byte count, which the driver only
# checks: the call without it, under the name the container serves.
TRAP_NAMES = {
    "glColorPointerBounds": "glColorPointer",
    "glNormalPointerBounds": "glNormalPointer",
    "glTexCoordPointerBounds": "glTexCoordPointer",
    "glVertexPointerBounds": "glVertexPointer",
    "glMatrixIndexPointerOESBounds": "glMatrixIndexPointerOES",
    "glPointSizePointerOESBounds": "glPointSizePointerOES",
    "glWeightPointerOESBounds": "glWeightPointerOES",
}


def read_dynsym(path: str) -> list[tuple[str, int]]:
    """Returns (name, {FUNC, OBJECT}) for every exported dynamic symbol."""
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise SystemExit(f"{path}: not a little-endian ELF32 file")

    (e_shoff,) = struct.unpack_from("<I", data, 0x20)
    (e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from("<HHH", data, 0x2E)

    sections = []
    for index in range(e_shnum):
        base = e_shoff + index * e_shentsize
        sections.append(struct.unpack_from("<IIIIIIIIII", data, base))

    def section_name(offset: int) -> str:
        header = sections[e_shstrndx]
        start = header[4] + offset
        end = data.index(b"\0", start)
        return data[start:end].decode("ascii", "replace")

    symbols: list[tuple[str, int]] = []
    seen: set[str] = set()
    for header in sections:
        if header[1] != SHT_DYNSYM:
            continue
        strtab = sections[header[6]]
        entries = header[5] // 16
        for index in range(entries):
            base = header[4] + index * 16
            st_name, _value, _size, st_info, st_other, st_shndx = struct.unpack_from(
                "<IIIBBH", data, base
            )
            if st_shndx == 0 or st_name == 0:
                continue
            bind = st_info >> 4
            kind = st_info & 0x0F
            if bind not in (STB_GLOBAL, STB_WEAK, STB_GNU_UNIQUE):
                continue
            if (st_other & 0x03) not in (0, 3):
                continue
            if kind in (STT_TLS, STT_GNU_IFUNC):
                continue
            if kind not in (STT_FUNC, STT_OBJECT):
                continue
            start = strtab[4] + st_name
            end = data.index(b"\0", start)
            name = data[start:end].decode("ascii", "replace")
            if not name or name in seen:
                continue
            seen.add(name)
            symbols.append((name, kind))
    return symbols


def hide(name: str) -> str:
    """The name a call or a library that only refuses is exported under."""
    return "_" + name[1:]


def emit_assembly(library: str, symbols: list[tuple[str, int]], hidden: bool = False) -> str:
    lines = [
        f"@ Generated by tools/gen_platform_shims.py for {library}. Do not edit.",
        f"@ Every entry point traps into Armbat's HLE registry by name.",
        "\t.syntax unified",
        "\t.arm",
        "",
    ]
    objects = []
    for name, kind in symbols:
        label = hide(name) if hidden else name
        if kind == STT_FUNC:
            lines += [
                "\t.text",
                f"\t.global {label}",
                f"\t.type {label}, %function",
                f"{label}:",
                "\tadr r12, 1f",
                "\tsvc #0xFFFE",
                "\tbx lr",
                "1:",
                f'\t.asciz "{TRAP_NAMES.get(name, name)}"',
                "\t.align 2",
                "",
            ]
        elif name in STRING_OBJECTS:
            lines += [
                "\t.data",
                f"\t.global {name}",
                f"\t.type {name}, %object",
                f"\t.size {name}, 4",
                f"{name}:",
                f"\t.word {name}_armbat_text",
                "\t.section .rodata",
                f"{name}_armbat_text:",
                f'\t.asciz "{STRING_OBJECTS[name]}"',
                "\t.data",
                "\t.align 2",
                "",
            ]
        else:
            # An exported object is a variable whose address the guest takes, so
            # it becomes a word pointing at a descriptor of its own. Distinct
            # addresses keep identity comparisons between the SL_IID_* values
            # working the way they do on a device. The descriptor also names its
            # own symbol: OpenSL ES asks for an interface by identity, and a name
            # is the only identity the container can read out of guest memory
            # without knowing the load address of this library.
            objects.append(name)
            lines += [
                "\t.data",
                f"\t.global {label}",
                f"\t.type {label}, %object",
                f"\t.size {label}, 4",
                f"{label}:",
                f"\t.word {name}_armbat_body",
                "\t.align 2",
                f"{name}_armbat_body:",
                "\t.word 0x41524254",
                f"\t.word {name}_armbat_id",
                "\t.word 0, 0",
                f"{name}_armbat_id:",
                f'\t.asciz "{name}"',
                "\t.align 2",
                "",
            ]
    lines.append('\t.section .note.GNU-stack,"",%progbits')
    lines.append("")
    return "\n".join(lines)


def write_newer(ndk: str, out_dir: str, sysroot: str, others: list[str]) -> int:
    """Writes <out>/newer.S and <out>/newer.map for runtime/guest/newer.c, and
    <out>/refused_names.inc for src/kernel/refused_imports.cpp."""
    stub_root = os.path.join(toolchain_dir(ndk), "sysroot", "usr", "lib", "arm-linux-androideabi")
    levels = [os.path.join(stub_root, level) for level in os.listdir(stub_root)
              if level.isdigit() and os.path.isfile(os.path.join(stub_root, level, "libc.so"))]
    lib_dir = os.path.join(out_dir, "lib")

    def missing(library: str, served: str) -> dict[str, int]:
        have = {name for name, _ in read_dynsym(served)}
        return {name: kind for level in levels
                if os.path.isfile(os.path.join(level, library))
                for name, kind in read_dynsym(os.path.join(level, library)) if name not in have}

    trampolines: dict[str, int] = {}
    for library in sorted(os.listdir(lib_dir)):
        trampolines.update(missing(library, os.path.join(lib_dir, library)))
    exports = set(trampolines)
    for library in ("libc.so", "libm.so", "libz.so", "libdl.so"):
        exports |= missing(library, os.path.join(sysroot, library)).keys()
    # The linker's own names, which it answers itself, and the global libraries'.
    for library in [os.path.join(sysroot, "libdl.so"), *others]:
        exports -= {name for name, _ in read_dynsym(library)}

    with open(os.path.join(out_dir, "newer.S"), "w", encoding="ascii", newline="\n") as handle:
        handle.write(emit_assembly("runtime/guest/newer.c", sorted(trampolines.items()), True))
    # What refused_imports.cpp looks for in an application's strong imports.
    refused = set(trampolines) | {library + ".so" for library in HIDDEN_LIBRARIES + OLD_LIBRARIES}
    for library in HIDDEN_LIBRARIES:
        for level in levels:
            stub = os.path.join(level, library + ".so")
            if os.path.isfile(stub):
                refused |= {name for name, _ in read_dynsym(stub)}
    hidden = {hide(name) for name in refused}
    if hidden & (refused | exports) or len(hidden) != len(refused):
        raise SystemExit("a hidden name is a real one: change hide()")
    with open(os.path.join(out_dir, "refused_names.inc"), "w", encoding="ascii", newline="\n") as handle:
        handle.write("// Generated by tools/gen_platform_shims.py --newer. Do not edit.\n")
        handle.write("".join(f'"{name}",\n' for name in sorted(refused)))
    names = sorted((exports - set(trampolines)) | {hide(name) for name in trampolines})
    with open(os.path.join(out_dir, "newer.map"), "w", encoding="ascii", newline="\n") as handle:
        handle.write("/* Generated by tools/gen_platform_shims.py --newer. Do not edit. */\n")
        handle.write("EXTERN(" + "\n".join(names) + ")\n")
        handle.write("VERSION { {\nglobal:\n" + "".join(f"{name};\n" for name in names))
        handle.write("local: *;\n}; }\n")
    print(f"newer: {len(names)} exports, {len(trampolines)} trampolines -> {out_dir}")
    return 0


def build_icu(ndk: str, out_dir: str, icu_dir: str) -> int:
    """Writes lib/libicu.so (API 31): the platform's C names without a version,
    each a jump into the ICU the container builds."""
    toolchain = toolchain_dir(ndk)
    stub_root = os.path.join(toolchain, "sysroot", "usr", "lib", "arm-linux-androideabi")
    names = sorted({name for level in os.listdir(stub_root)
                    if level.isdigit() and os.path.isfile(os.path.join(stub_root, level, "libicu.so"))
                    for name, _ in read_dynsym(os.path.join(stub_root, level, "libicu.so"))})
    libraries = [os.path.join(icu_dir, name) for name in ("libicuuc.so", "libicui18n.so")]
    versioned = {}
    for library in libraries:
        for name, _ in read_dynsym(library):
            plain, _, suffix = name.rpartition("_")
            if plain and suffix.isdigit():
                versioned[plain] = max(versioned.get(plain, 0), int(suffix))
    absent = [name for name in names if name not in versioned]
    if absent:
        raise SystemExit(f"libicu: {icu_dir} has no {' '.join(absent)}")
    lines = ["@ Generated by tools/gen_platform_shims.py --icu. Do not edit.",
             "\t.syntax unified", "\t.arm", "\t.text"]
    for name in names:
        lines += [f"\t.global {name}", f"\t.type {name}, %function", f"{name}:",
                  f"\tb {name}_{versioned[name]}"]
    lines += ['\t.section .note.GNU-stack,"",%progbits', ""]
    for directory in ("asm", "lib"):
        os.makedirs(os.path.join(out_dir, directory), exist_ok=True)
    source = os.path.join(out_dir, "asm", "libicu.S")
    with open(source, "w", encoding="ascii", newline="\n") as handle:
        handle.write("\n".join(lines))
    result = subprocess.run([
        os.path.join(toolchain, "bin", "clang.exe" if os.name == "nt" else "clang"),
        "--target=armv7a-linux-androideabi21", "-shared", "-nostdlib", "-Wl,-soname,libicu.so",
        "-Wl,--build-id=none", "-Wl,--hash-style=both", "-Wl,-z,noexecstack", "-Wl,--no-undefined",
        "-o", os.path.join(out_dir, "lib", "libicu.so"), source, *libraries])
    print(f"libicu: {len(names)} functions")
    return result.returncode


def toolchain_dir(ndk: str) -> str:
    prebuilt = os.path.join(ndk, "toolchains", "llvm", "prebuilt")
    platforms = os.listdir(prebuilt)
    if not platforms:
        raise SystemExit(f"{prebuilt}: no prebuilt toolchain")
    return os.path.join(prebuilt, platforms[0])


def build(ndk: str, out_dir: str, api: int, libraries: list[str], gl_xml: str | None = None) -> int:
    toolchain = toolchain_dir(ndk)
    bin_dir = os.path.join(toolchain, "bin")
    clang = os.path.join(bin_dir, "clang.exe" if os.name == "nt" else "clang")
    stub_root = os.path.join(
        toolchain, "sysroot", "usr", "lib", "arm-linux-androideabi", str(api)
    )
    if not os.path.isdir(stub_root):
        raise SystemExit(f"{stub_root}: no API {api} stub libraries")

    text_dir = os.path.join(out_dir, "asm")
    lib_dir = os.path.join(out_dir, "lib")
    os.makedirs(text_dir, exist_ok=True)
    os.makedirs(lib_dir, exist_ok=True)
    gl_extension_commands = gles2_extension_commands(gl_xml) if gl_xml else []

    for library in libraries:
        stub = os.path.join(stub_root, library + ".so")
        if not os.path.isfile(stub):
            print(f"skip {library}: no API {api} stub", file=sys.stderr)
            continue
        symbols = read_dynsym(stub)
        names = {name for name, _ in symbols}
        for extra in EXTRA_SYMBOL_SOURCES.get(library, []):
            extra_stub = os.path.join(stub_root, extra + ".so")
            if not os.path.isfile(extra_stub):
                print(f"{library}: no API {api} {extra} stub to merge", file=sys.stderr)
                continue
            for name, kind in read_dynsym(extra_stub):
                if name not in names:
                    names.add(name)
                    symbols.append((name, kind))
        for name in NEWER_FUNCTIONS.get(library, []):
            if name not in names:
                names.add(name)
                symbols.append((name, STT_FUNC))
        for name in NEWER_OBJECTS.get(library, []):
            if name not in names:
                names.add(name)
                symbols.append((name, STT_OBJECT))
        if library in GL_EXTENSION_EXPORTS:
            for name in gl_extension_commands:
                if name not in names:
                    names.add(name)
                    symbols.append((name, STT_FUNC))
        funcs = sum(1 for _, kind in symbols if kind == STT_FUNC)
        hidden = library in HIDDEN_LIBRARIES
        file_name = hide(library) if hidden else library
        source = os.path.join(text_dir, library + ".S")
        with open(source, "w", encoding="ascii", newline="\n") as handle:
            handle.write(emit_assembly(library, symbols, hidden))
        target = os.path.join(lib_dir, file_name + ".so")
        command = [
            clang,
            "--target=armv7a-linux-androideabi" + str(api),
            "-march=armv7-a",
            "-mfloat-abi=softfp",
            "-mfpu=vfpv3-d16",
            "-O2",
            "-fPIC",
            "-shared",
            "-nostdlib",
            "-Wl,-soname," + file_name + ".so",
            "-Wl,--build-id=none",
            # Old guest loaders bundled inside games (Unity's proxy stubs, for
            # one) predate DT_GNU_HASH and walk the SysV bucket/chain table
            # without checking that it exists: a library carrying only the GNU
            # table makes them divide by a zero bucket count. System libraries
            # of that era carried both, so the shims do too.
            "-Wl,--hash-style=both",
            "-Wl,-z,noexecstack",
            "-o",
            target,
            source,
            "-Wl,--no-as-needed",
            *(os.path.join(stub_root, needed + ".so") for needed in SHIM_NEEDED.get(library, [])),
        ]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode != 0:
            sys.stderr.write(result.stdout)
            sys.stderr.write(result.stderr)
            return result.returncode
        print(f"{library}: {funcs} functions, {len(symbols) - funcs} objects -> {target}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ndk", required=True, help="Android NDK root")
    parser.add_argument("--out", required=True, help="output directory")
    parser.add_argument("--api", type=int, default=24)
    parser.add_argument("--gl", help="Khronos gl.xml: the GLES shims also export its ES 2+ extension commands")
    parser.add_argument("--newer", metavar="SYSROOT_LIB",
                        help="write newer.S and newer.map from the shims already in --out")
    parser.add_argument("--icu", metavar="DIR",
                        help="write libicu.so over the libicuuc.so and libicui18n.so of DIR")
    parser.add_argument("libraries", nargs="*", default=DEFAULT_LIBRARIES,
                        help="with --newer: files whose exports are served already")
    arguments = parser.parse_args()
    if arguments.newer:
        return write_newer(arguments.ndk, arguments.out, arguments.newer, arguments.libraries)
    if arguments.icu:
        return build_icu(arguments.ndk, arguments.out, arguments.icu)
    return build(arguments.ndk, arguments.out, arguments.api, arguments.libraries, arguments.gl)


if __name__ == "__main__":
    raise SystemExit(main())

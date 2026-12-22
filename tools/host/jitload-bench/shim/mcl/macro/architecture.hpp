/* Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * Shadows mcl's own header in jitload-bench: Dynarmic's arm64 backend is
 * compiled into an x86-64 program that writes arm64 code and never runs it.
 */

#pragma once

#define MCL_ARCHITECTURE arm64
#define MCL_ARCHITECTURE_ARM64 1

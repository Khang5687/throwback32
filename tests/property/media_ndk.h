// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The NDK's headers on a host compiler: the marks bionic and clang give a
// meaning to are nothing here. Include before the first NDK header.
#pragma once

#ifndef __INTRODUCED_IN
#define __INTRODUCED_IN(level)
#endif
#ifndef __INTRODUCED_IN_32
#define __INTRODUCED_IN_32(level)
#endif
#ifndef __INTRODUCED_IN_64
#define __INTRODUCED_IN_64(level)
#endif
#ifndef __DEPRECATED_IN
#define __DEPRECATED_IN(...)
#endif
#ifndef __REMOVED_IN
#define __REMOVED_IN(...)
#endif
#ifndef __clang__
#define _Nonnull
#define _Nullable
#define _Null_unspecified
#endif
#define SL_API_DEPRECATED(level)

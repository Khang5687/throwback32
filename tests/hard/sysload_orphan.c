// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// libtb32_sysload_orphan.so: needs libtb32_sysload_dep.so like sysload.c, but
// tb32-guest-file copies it into a folder without that file, so its load has
// to fail with the linker's own reason instead of crashing or looping.
int sysload_dep_value(void);

int sysload_orphan_value(void) { return sysload_dep_value(); }

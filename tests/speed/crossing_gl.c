// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Host build only: the libGLESv2.so tb32-crossing-bench draws into. The GLES
// layer opens the platform's library by this name; these entries do nothing,
// so the bench times the crossing and not a driver.

__attribute__((visibility("default"))) void glDrawElements(unsigned mode, int count, unsigned type,
                                                           const void* indices) {
    (void)mode;
    (void)count;
    (void)type;
    (void)indices;
}

__attribute__((visibility("default"))) void glBindBuffer(unsigned target, unsigned buffer) {
    (void)target;
    (void)buffer;
}

__attribute__((visibility("default"))) unsigned glGetError(void) { return 0; }

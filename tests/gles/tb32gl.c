// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// tb32-gl: the GLES/EGL layer's end-to-end test, headless under
// throwback32-run. A 64x64 pbuffer with an ES 3 context, then an ES 1 one:
// EGL 1.5 and KHR calls the generator serves (eglQueryContext, fence syncs
// with a 64-bit timeout), an EGLImage made from a texture and bound with
// glEGLImageTargetTexture2DOES, the extension list and its count, an OES alias
// of a core call, buffer maps (respecified while mapped), the getter overrides,
// the compressed format list, a vertex attribute's own buffer, and ES 1.1
// fixed-point calls fetched through eglGetProcAddress.
//
// Every check prints one "GL <what> PASS|FAIL" line (stdout and logcat tag
// tb32gl); the last line is "GL DONE fails=N".
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <android/log.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails;

static void say(const char* format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    printf("%s\n", line);
    fflush(stdout);
    __android_log_write(ANDROID_LOG_INFO, "tb32gl", line);
}

static int check(int ok, const char* what) {
    say("GL %s %s", what, ok ? "PASS" : "FAIL");
    if (!ok) {
        g_fails++;
    }
    return ok;
}

static void* proc(const char* name) {
    return (void*)eglGetProcAddress(name);
}

static void drain_errors(void) {
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {
    }
}

// Counts the space-separated names in an extension string.
static int count_names(const char* list) {
    int count = 0;
    int in_name = 0;
    for (const char* c = list; *c != '\0'; ++c) {
        if (*c == ' ') {
            in_name = 0;
        } else if (!in_name) {
            in_name = 1;
            ++count;
        }
    }
    return count;
}

static void test_strings(void) {
    const char* version = (const char*)glGetString(GL_VERSION);
    check(version != NULL && strncmp(version, "OpenGL ES 3.0", 13) == 0, "es3.version_string");
    GLint major = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    GLint64 major64 = 0;
    glGetInteger64v(GL_MAJOR_VERSION, &major64);
    GLfloat major_float = 0;
    glGetFloatv(GL_MAJOR_VERSION, &major_float);
    check(major == 3 && major64 == 3 && major_float == 3.0f, "es3.major_version_all_getters");

    const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
    GLint count = -1;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    GLint64 count64 = -1;
    glGetInteger64v(GL_NUM_EXTENSIONS, &count64);
    const int listed = extensions != NULL ? count_names(extensions) : -1;
    say("GL info: %d extensions offered", listed);
    check(listed > 0 && count == listed && count64 == listed, "es3.num_extensions_matches_list");
    int same = count > 0;
    for (GLint i = 0; same && i < count; ++i) {
        const char* name = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        const size_t length = name != NULL ? strlen(name) : 0;
        const char* at = name != NULL ? strstr(extensions, name) : NULL;
        same = at != NULL && (at[length] == ' ' || at[length] == '\0');
    }
    check(same, "es3.get_stringi_names_in_list");
    check(extensions != NULL && strstr(extensions, "GL_EXT_buffer_storage") == NULL,
          "es3.buffer_storage_hidden");
}

static void test_vertex_array_alias(void) {
    PFNGLGENVERTEXARRAYSOESPROC gen = (PFNGLGENVERTEXARRAYSOESPROC)proc("glGenVertexArraysOES");
    PFNGLBINDVERTEXARRAYOESPROC bind = (PFNGLBINDVERTEXARRAYOESPROC)proc("glBindVertexArrayOES");
    PFNGLISVERTEXARRAYOESPROC is = (PFNGLISVERTEXARRAYOESPROC)proc("glIsVertexArrayOES");
    PFNGLDELETEVERTEXARRAYSOESPROC del =
        (PFNGLDELETEVERTEXARRAYSOESPROC)proc("glDeleteVertexArraysOES");
    if (!check(gen != NULL && bind != NULL && is != NULL && del != NULL, "alias.oes_vao_procs")) {
        return;
    }
    GLuint vao = 0;
    gen(1, &vao);
    bind(vao);
    GLint bound = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &bound);
    check(vao != 0 && is(vao) && bound == (GLint)vao, "alias.oes_vao_binds_core_vao");
    bind(0);
    del(1, &vao);
}

static void test_unserved_extension_proc(void) {
    // An NV command neither the layer nor (on Adreno) the driver serves.
    check(proc("glCoverageMaskNV") == NULL, "proc.unserved_extension_is_null");
    check(proc("eglQueryContext") != NULL, "proc.egl_core_resolves");
}

static void test_syncs(EGLDisplay display) {
    PFNEGLCREATESYNCKHRPROC create_khr = (PFNEGLCREATESYNCKHRPROC)proc("eglCreateSyncKHR");
    PFNEGLCLIENTWAITSYNCKHRPROC wait_khr =
        (PFNEGLCLIENTWAITSYNCKHRPROC)proc("eglClientWaitSyncKHR");
    PFNEGLDESTROYSYNCKHRPROC destroy_khr = (PFNEGLDESTROYSYNCKHRPROC)proc("eglDestroySyncKHR");
    if (check(create_khr != NULL && wait_khr != NULL && destroy_khr != NULL, "sync.khr_procs")) {
        glClear(GL_COLOR_BUFFER_BIT);
        EGLSyncKHR sync = create_khr(display, EGL_SYNC_FENCE_KHR, NULL);
        const EGLint result = sync != EGL_NO_SYNC_KHR
                                  ? wait_khr(display, sync, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR,
                                             1000000000ull)
                                  : 0;
        check(result == EGL_CONDITION_SATISFIED_KHR, "sync.khr_fence_signals");
        if (sync != EGL_NO_SYNC_KHR) {
            check(destroy_khr(display, sync) == EGL_TRUE, "sync.khr_destroy");
        }
    }
    typedef EGLSync (*CreateSync)(EGLDisplay, EGLenum, const EGLAttrib*);
    typedef EGLint (*ClientWaitSync)(EGLDisplay, EGLSync, EGLint, EGLTime);
    typedef EGLBoolean (*GetSyncAttrib)(EGLDisplay, EGLSync, EGLint, EGLAttrib*);
    typedef EGLBoolean (*DestroySync)(EGLDisplay, EGLSync);
    CreateSync create = (CreateSync)proc("eglCreateSync");
    ClientWaitSync wait = (ClientWaitSync)proc("eglClientWaitSync");
    GetSyncAttrib attrib = (GetSyncAttrib)proc("eglGetSyncAttrib");
    DestroySync destroy = (DestroySync)proc("eglDestroySync");
    if (check(create != NULL && wait != NULL && attrib != NULL && destroy != NULL,
              "sync.egl15_procs")) {
        glClear(GL_COLOR_BUFFER_BIT);
        const EGLAttrib none[] = {EGL_NONE};
        EGLSync sync = create(display, EGL_SYNC_FENCE, none);
        const EGLint result =
            sync != EGL_NO_SYNC ? wait(display, sync, EGL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull)
                                : 0;
        EGLAttrib type = 0;
        const EGLBoolean got = sync != EGL_NO_SYNC && attrib(display, sync, EGL_SYNC_TYPE, &type);
        check(result == EGL_CONDITION_SATISFIED && got && type == EGL_SYNC_FENCE,
              "sync.egl15_fence_signals");
        if (sync != EGL_NO_SYNC) {
            destroy(display, sync);
        }
    }
}

static GLuint make_fbo(GLuint texture) {
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    return fbo;
}

static void test_egl_image(EGLDisplay display, EGLContext context) {
    PFNEGLCREATEIMAGEKHRPROC create = (PFNEGLCREATEIMAGEKHRPROC)proc("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy = (PFNEGLDESTROYIMAGEKHRPROC)proc("eglDestroyImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC target =
        (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)proc("glEGLImageTargetTexture2DOES");
    if (!check(create != NULL && destroy != NULL && target != NULL, "image.procs")) {
        return;
    }
    unsigned char pixels[4 * 4 * 4];
    for (int i = 0; i < 16; ++i) {
        pixels[i * 4 + 0] = 0x20;
        pixels[i * 4 + 1] = 0xc0;
        pixels[i * 4 + 2] = 0x40;
        pixels[i * 4 + 3] = 0xff;
    }
    GLuint source = 0;
    glGenTextures(1, &source);
    glBindTexture(GL_TEXTURE_2D, source);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const EGLint attribs[] = {EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_IMAGE_PRESERVED_KHR, EGL_TRUE,
                              EGL_NONE};
    EGLImageKHR image = create(display, context, EGL_GL_TEXTURE_2D_KHR,
                               (EGLClientBuffer)(uintptr_t)source, attribs);
    if (!check(image != EGL_NO_IMAGE_KHR, "image.create_from_texture")) {
        say("GL info: eglGetError 0x%x", eglGetError());
        glDeleteTextures(1, &source);
        return;
    }
    GLuint sibling = 0;
    glGenTextures(1, &sibling);
    glBindTexture(GL_TEXTURE_2D, sibling);
    drain_errors();
    target(GL_TEXTURE_2D, (GLeglImageOES)image);
    check(glGetError() == GL_NO_ERROR, "image.target_texture_no_error");
    GLuint fbo = make_fbo(sibling);
    unsigned char read[4] = {0, 0, 0, 0};
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, read);
    }
    say("GL info: image sibling pixel %02x%02x%02x%02x", read[0], read[1], read[2], read[3]);
    check(read[0] == 0x20 && read[1] == 0xc0 && read[2] == 0x40, "image.sibling_reads_source");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &sibling);
    glDeleteTextures(1, &source);
    check(destroy(display, image) == EGL_TRUE, "image.destroy");
}

static void test_buffer_maps(void) {
    unsigned char data[256];
    for (int i = 0; i < 256; ++i) {
        data[i] = (unsigned char)i;
    }
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof data, data, GL_DYNAMIC_DRAW);
    const unsigned char* read = glMapBufferRange(GL_ARRAY_BUFFER, 0, 256, GL_MAP_READ_BIT);
    check(read != NULL && read[7] == 7 && read[255] == 255, "map.read_sees_contents");
    glUnmapBuffer(GL_ARRAY_BUFFER);

    unsigned char* write = glMapBufferRange(GL_ARRAY_BUFFER, 16, 16,
                                            GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
    if (write != NULL) {
        memset(write, 0xab, 16);
    }
    const GLboolean unmapped = glUnmapBuffer(GL_ARRAY_BUFFER);
    read = glMapBufferRange(GL_ARRAY_BUFFER, 0, 256, GL_MAP_READ_BIT);
    check(write != NULL && unmapped && read != NULL && read[15] == 15 && read[16] == 0xab &&
              read[31] == 0xab && read[32] == 32,
          "map.write_range_lands");
    glUnmapBuffer(GL_ARRAY_BUFFER);

    // New storage while mapped unmaps the buffer; the next unmap is an error,
    // not a copy through the old mapping.
    write = glMapBufferRange(GL_ARRAY_BUFFER, 0, 256, GL_MAP_WRITE_BIT);
    glBufferData(GL_ARRAY_BUFFER, sizeof data, data, GL_DYNAMIC_DRAW);
    drain_errors();
    const GLboolean second = glUnmapBuffer(GL_ARRAY_BUFFER);
    const GLenum error = glGetError();
    void* pointer = (void*)1;
    glGetBufferPointerv(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &pointer);
    check(write != NULL && second == GL_FALSE && error == GL_INVALID_OPERATION && pointer == NULL,
          "map.respecified_buffer_is_unmapped");
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &buffer);
}

static void test_getters(void) {
    GLint formats = 0;
    glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &formats);
    say("GL info: %d compressed texture formats", formats);
    if (formats > 0 && formats < 4096) {
        GLint* list = calloc((size_t)formats + 1, sizeof(GLint));
        list[formats] = 0x7eadbeef;
        glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS, list);
        check(list[formats] == 0x7eadbeef && list[0] != 0 && list[formats - 1] != 0,
              "get.compressed_formats_full_list");
        free(list);
    } else {
        check(formats == 0, "get.compressed_formats_full_list");
    }
    GLfloat clear[4] = {0, 0, 0, 0};
    glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    check(clear[0] == 0.25f && clear[1] == 0.5f && clear[2] == 0.75f && clear[3] == 1.0f,
          "get.color_clear_value");

    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, 64, NULL, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, (const void*)16);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    void* pointer = NULL;
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
    check(pointer == (void*)16, "get.attrib_pointer_is_its_buffer_offset");
    glDeleteBuffers(1, &buffer);
}

static void test_es1(EGLDisplay display, EGLConfig config, EGLSurface surface) {
    const EGLint attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, attribs);
    if (!check(context != EGL_NO_CONTEXT, "es1.create_context")) {
        return;
    }
    if (!check(eglMakeCurrent(display, surface, surface, context) == EGL_TRUE,
               "es1.make_current")) {
        eglDestroyContext(display, context);
        return;
    }
    EGLint version = 0;
    eglQueryContext(display, context, EGL_CONTEXT_CLIENT_VERSION, &version);
    check(version == 1, "es1.query_context_version");
    const char* text = (const char*)glGetString(GL_VERSION);
    check(text != NULL && strncmp(text, "OpenGL ES-CM 1.1", 16) == 0, "es1.version_string");

    typedef void (*ClearColorx)(GLfixed, GLfixed, GLfixed, GLfixed);
    typedef void (*GetTexEnviv)(GLenum, GLenum, GLint*);
    ClearColorx clear_colorx = (ClearColorx)proc("glClearColorx");
    GetTexEnviv get_tex_enviv = (GetTexEnviv)proc("glGetTexEnviv");
    if (check(clear_colorx != NULL && get_tex_enviv != NULL, "es1.fixed_point_procs")) {
        clear_colorx(0x10000, 0x8000, 0, 0x10000);
        glClear(GL_COLOR_BUFFER_BIT);
        unsigned char pixel[4] = {0, 0, 0, 0};
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        say("GL info: es1 clear pixel %02x%02x%02x%02x", pixel[0], pixel[1], pixel[2], pixel[3]);
        check(pixel[0] == 0xff && pixel[1] >= 0x7f && pixel[1] <= 0x81 && pixel[2] == 0,
              "es1.clear_colorx");
        GLint mode = 0;
        get_tex_enviv(0x2300 /* GL_TEXTURE_ENV */, 0x2200 /* GL_TEXTURE_ENV_MODE */, &mode);
        check(mode == 0x2100 /* GL_MODULATE */, "es1.get_tex_enviv");
    }
    const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
    check(extensions != NULL && extensions[0] != '\0', "es1.extensions_listed");
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context);
}

int main(void) {
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0;
    EGLint minor = 0;
    if (!check(display != EGL_NO_DISPLAY && eglInitialize(display, &major, &minor),
               "egl.initialize")) {
        say("GL DONE fails=%d", g_fails);
        return 1;
    }
    say("GL info: EGL %d.%d", major, minor);
    const char* display_extensions = eglQueryString(display, EGL_EXTENSIONS);
    const char* client_extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    check(display_extensions != NULL && strstr(display_extensions, "EGL_KHR_stream") == NULL,
          "egl.display_extensions");
    check(client_extensions == NULL || display_extensions != client_extensions,
          "egl.client_extensions_own_cell");
    check(eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE && eglQueryAPI() == EGL_OPENGL_ES_API,
          "egl.bind_query_api");

    const EGLint config_attribs[] = {EGL_RENDERABLE_TYPE,
                                     EGL_OPENGL_ES3_BIT_KHR | EGL_OPENGL_ES_BIT,
                                     EGL_SURFACE_TYPE,
                                     EGL_PBUFFER_BIT,
                                     EGL_RED_SIZE,
                                     8,
                                     EGL_GREEN_SIZE,
                                     8,
                                     EGL_BLUE_SIZE,
                                     8,
                                     EGL_ALPHA_SIZE,
                                     8,
                                     EGL_NONE};
    EGLConfig config = NULL;
    EGLint configs = 0;
    if (!check(eglChooseConfig(display, config_attribs, &config, 1, &configs) && configs > 0,
               "egl.choose_config")) {
        say("GL DONE fails=%d", g_fails);
        return 1;
    }
    const EGLint surface_attribs[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
    EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attribs);
    const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs);
    if (!check(surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
                   eglMakeCurrent(display, surface, surface, context),
               "es3.context_current")) {
        say("GL DONE fails=%d", g_fails);
        return 1;
    }
    EGLint version = 0;
    check(eglQueryContext(display, context, EGL_CONTEXT_CLIENT_VERSION, &version) &&
              version == 3,
          "es3.query_context_version");

    test_strings();
    test_vertex_array_alias();
    test_unserved_extension_proc();
    test_syncs(display);
    test_egl_image(display, context);
    test_buffer_maps();
    test_getters();

    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context);
    test_es1(display, config, surface);

    eglDestroySurface(display, surface);
    check(eglReleaseThread() == EGL_TRUE, "egl.release_thread");
    eglTerminate(display);
    say("GL DONE fails=%d", g_fails);
    return g_fails == 0 ? 0 : 1;
}

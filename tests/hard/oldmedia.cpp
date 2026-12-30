// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A library that needs Android 4's private libstagefright, libutils and libui,
// as Adobe AIR's libCore.so of 2013 does (Chemist Free 3.2.3): it loads, the
// classes that hold things work, there is no decoder, and dlopen of the real
// names still finds nothing. The declarations are AIR's side of the interface:
// it allocates the objects itself. Exit status: the failure count.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

inline void* operator new(size_t, void* where) noexcept { return where; }
void operator delete(void* block) noexcept { free(block); }
void operator delete(void* block, size_t) noexcept { free(block); }

namespace android {
class RefBase {
public:
    void incStrong(const void* id) const;
    void decStrong(const void* id) const;

protected:
    RefBase();
    virtual ~RefBase();
    virtual void onFirstRef();
    virtual void onLastStrongRef(const void* id);
    virtual bool onIncStrongAttempted(unsigned int flags, const void* id);
    virtual void onLastWeakRef(const void* id);
    void* refs;
};
class MediaSource : public RefBase {
public:
    MediaSource();
    virtual ~MediaSource();
    virtual int start(void*) = 0;
};
class MetaData : public RefBase {
public:
    MetaData();
    bool setCString(unsigned int key, const char* value);
    bool setInt32(unsigned int key, int value);
    bool setInt64(unsigned int key, long long value);
    bool setData(unsigned int key, unsigned int type, const void* data, size_t size);
    bool findCString(unsigned int key, const char** value);
    bool findInt32(unsigned int key, int* value);
    bool findInt64(unsigned int key, long long* value);

protected:
    virtual ~MetaData();
    void* list[5];
};
template <typename T>
struct sp {
    ~sp() { pointer->decStrong(this); }
    T* pointer;
};
class MediaBuffer {
public:
    explicit MediaBuffer(size_t size);
    void release();
    void* data() const;
    size_t size() const;
    size_t range_offset() const;
    size_t range_length() const;
    void set_range(size_t offset, size_t length);
    sp<MetaData> meta_data();

protected:
    virtual ~MediaBuffer();
    void* words[10];
};
class OMXClient {
public:
    OMXClient();
    int connect();
    void* service;
};
class GraphicBuffer {
public:
    GraphicBuffer(unsigned int width, unsigned int height, int format, unsigned int usage);
    int initCheck() const;
    char room[256];
};
int bitsPerPixel(int format);
extern const char* MEDIA_MIMETYPE_AUDIO_AAC;
}  // namespace android

namespace {

int failures = 0;
void Check(const char* name, bool good) {
    printf("%s %s\n", good ? "PASS" : "FAIL", name);
    failures += !good;
}

int first = 0, last = 0, gone = 0;
class Source : public android::MediaSource {
public:
    ~Source() override { ++gone; }
    void onFirstRef() override { ++first; }
    void onLastStrongRef(const void*) override { ++last; }
    int start(void*) override { return 7; }
};

}  // namespace

int main() {
    using namespace android;
    static_assert(sizeof(MetaData) == 28 && sizeof(MediaBuffer) == 44, "AIR's sizes");

    Source* const source = new (malloc(sizeof(Source))) Source;
    source->incStrong(nullptr);
    source->incStrong(nullptr);
    source->decStrong(nullptr);
    Check("refbase.held", first == 1 && last == 0 && gone == 0 && source->start(nullptr) == 7);
    source->decStrong(nullptr);
    Check("refbase.gone", first == 1 && last == 1 && gone == 1);

    MetaData* const meta = new (malloc(sizeof(MetaData))) MetaData;
    meta->incStrong(nullptr);
    char mime[] = "video/avc";
    const bool fresh = !meta->setCString('mime', mime) && !meta->setInt32('widt', 320) &&
                       !meta->setInt64('time', 0x123456789LL) && !meta->setData('avcc', 'avcc', mime, 0);
    mime[0] = 'x';
    const char* text = nullptr;
    int width = 0;
    long long time = 0;
    Check("metadata.kept", fresh && meta->findCString('mime', &text) && strcmp(text, "video/avc") == 0 &&
                               meta->findInt32('widt', &width) && width == 320 &&
                               meta->findInt64('time', &time) && time == 0x123456789LL);
    Check("metadata.replaced", meta->setInt32('widt', 640) && meta->findInt32('widt', &width) && width == 640);
    Check("metadata.other", !meta->findInt32('heig', &width) && !meta->findInt32('mime', &width) && width == 640);
    meta->decStrong(nullptr);

    MediaBuffer* const buffer = new (malloc(sizeof(MediaBuffer))) MediaBuffer(1000);
    memset(buffer->data(), 1, 1000);
    const bool whole = buffer->size() == 1000 && buffer->range_offset() == 0 && buffer->range_length() == 1000;
    buffer->set_range(10, 20);
    {
        const sp<MetaData> about = buffer->meta_data();
        about.pointer->setInt64('time', 5);
    }
    time = 0;
    {
        const sp<MetaData> about = buffer->meta_data();
        about.pointer->findInt64('time', &time);
    }
    Check("buffer", whole && buffer->range_offset() == 10 && buffer->range_length() == 20 && time == 5);
    buffer->release();

    OMXClient client;
    Check("no.decoder", client.connect() != 0 && client.service == nullptr);
    GraphicBuffer picture(64, 64, 4, 0);
    Check("no.graphicbuffer", picture.initCheck() != 0);
    Check("constants", bitsPerPixel(1) == 32 && bitsPerPixel(4) == 16 && strcmp(MEDIA_MIMETYPE_AUDIO_AAC, "audio/mp4a-latm") == 0);
    Check("dlopen.absent", dlopen("libstagefright.so", RTLD_NOW) == nullptr && dlopen("libutils.so", RTLD_NOW) == nullptr &&
                               dlopen("libui.so", RTLD_NOW) == nullptr);

    printf("OLDMEDIA DONE (%d failure(s))\n", failures);
    return failures;
}

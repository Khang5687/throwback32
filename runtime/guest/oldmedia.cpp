// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The part of Android 2.2-4.x's private libstagefright, libutils and libui that
// Adobe AIR links. An AIR game of 2012-2014 carries a libCore.so that needs
// these three by name; without them it does not load and the game closes at once
// (Chemist Free 3.2.3). It uses them for video on the phone's own decoder.
//
// Classes that only hold things work as Android 4's do: reference counts, the
// key/value list, the buffer. The decoder service does not answer: OMXClient::
// connect() is an error, and AIR takes that as "no such decoder" and decodes
// itself. A GraphicBuffer says that it has no memory.
//
// Built as _ibstagefright.so, _ibutils.so and _ibui.so: only a library that
// cannot load without them gets here (src/kernel/refused_imports.cpp), and
// dlopen of the real names still finds nothing.
//
// The layouts are the caller's: it allocates the objects, with the sizes in the
// static_asserts, and derives from RefBase and MediaSource. It frees with the
// libc's free, as Android's operator delete does.
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

inline void* operator new(size_t, void* where) noexcept { return where; }
void operator delete(void* block) noexcept { free(block); }
void operator delete(void* block, size_t) noexcept { free(block); }

namespace android {

typedef int32_t status_t;
constexpr status_t kNoInit = -19;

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

private:
    // The count before the first reference, as in AOSP: that one calls onFirstRef.
    static constexpr int32_t kFresh = 1 << 28;
    int32_t* count_;
};

RefBase::RefBase() : count_(static_cast<int32_t*>(malloc(sizeof(int32_t)))) { *count_ = kFresh; }
RefBase::~RefBase() { free(count_); }
void RefBase::onFirstRef() {}
void RefBase::onLastStrongRef(const void*) {}
bool RefBase::onIncStrongAttempted(unsigned int flags, const void*) { return (flags & 1) != 0; }
void RefBase::onLastWeakRef(const void*) {}

void RefBase::incStrong(const void*) const {
    if (__atomic_fetch_add(count_, 1, __ATOMIC_RELAXED) == kFresh) {
        __atomic_fetch_sub(count_, kFresh, __ATOMIC_RELAXED);
        const_cast<RefBase*>(this)->onFirstRef();
    }
}

void RefBase::decStrong(const void* id) const {
    if (__atomic_fetch_sub(count_, 1, __ATOMIC_ACQ_REL) == 1) {
        const_cast<RefBase*>(this)->onLastStrongRef(id);
        delete this;
    }
}

// The base of the caller's own sources; every other method is the caller's.
class MediaSource : public RefBase {
public:
    MediaSource();
    virtual ~MediaSource();
};
static_assert(sizeof(MediaSource) == 8);
MediaSource::MediaSource() {}
MediaSource::~MediaSource() {}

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

private:
    enum : unsigned int { kCString = 'cstr', kInt32 = 'in32', kInt64 = 'in64' };
    struct Item {
        Item* next;
        unsigned int key;
        unsigned int type;
        size_t size;
        alignas(8) char data[];
    };
    const Item* Find(unsigned int key, unsigned int type) const {
        for (const Item* item = items_; item != nullptr; item = item->next) {
            if (item->key == key) return item->type == type ? item : nullptr;
        }
        return nullptr;
    }
    Item* items_ = nullptr;
};
static_assert(sizeof(MetaData) <= 28);

MetaData::MetaData() {}
MetaData::~MetaData() {
    while (items_ != nullptr) {
        Item* const next = items_->next;
        free(items_);
        items_ = next;
    }
}

bool MetaData::setData(unsigned int key, unsigned int type, const void* data, size_t size) {
    bool replaced = false;
    for (Item** at = &items_; *at != nullptr; at = &(*at)->next) {
        if ((*at)->key == key) {
            Item* const old = *at;
            *at = old->next;
            free(old);
            replaced = true;
            break;
        }
    }
    Item* const item = static_cast<Item*>(malloc(sizeof(Item) + size));
    if (item == nullptr) return replaced;
    item->next = items_;
    item->key = key;
    item->type = type;
    item->size = size;
    memcpy(item->data, data, size);
    items_ = item;
    return replaced;
}

bool MetaData::setCString(unsigned int key, const char* value) {
    return setData(key, kCString, value, strlen(value) + 1);
}
bool MetaData::setInt32(unsigned int key, int value) { return setData(key, kInt32, &value, sizeof(value)); }
bool MetaData::setInt64(unsigned int key, long long value) {
    return setData(key, kInt64, &value, sizeof(value));
}

bool MetaData::findCString(unsigned int key, const char** value) {
    const Item* const item = Find(key, kCString);
    if (item != nullptr) *value = item->data;
    return item != nullptr;
}
bool MetaData::findInt32(unsigned int key, int* value) {
    const Item* const item = Find(key, kInt32);
    if (item != nullptr) memcpy(value, item->data, sizeof(*value));
    return item != nullptr;
}
bool MetaData::findInt64(unsigned int key, long long* value) {
    const Item* const item = Find(key, kInt64);
    if (item != nullptr) memcpy(value, item->data, sizeof(*value));
    return item != nullptr;
}

// Returned by value from MediaBuffer::meta_data(): one pointer, one reference.
template <typename T>
struct sp {
    explicit sp(T* object) : pointer(object) { pointer->incStrong(this); }
    sp(const sp& other) : pointer(other.pointer) { pointer->incStrong(this); }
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

private:
    void* data_;
    size_t size_;
    size_t offset_ = 0;
    size_t length_;
    MetaData* meta_;
};
static_assert(sizeof(MediaBuffer) <= 44);

MediaBuffer::MediaBuffer(size_t size)
    : data_(malloc(size)), size_(size), length_(size), meta_(new (malloc(sizeof(MetaData))) MetaData) {
    meta_->incStrong(this);
}
MediaBuffer::~MediaBuffer() {
    free(data_);
    meta_->decStrong(this);
}
// Nobody but the caller holds one: there is no decoder that would.
void MediaBuffer::release() { delete this; }
void* MediaBuffer::data() const { return data_; }
size_t MediaBuffer::size() const { return size_; }
size_t MediaBuffer::range_offset() const { return offset_; }
size_t MediaBuffer::range_length() const { return length_; }
void MediaBuffer::set_range(size_t offset, size_t length) {
    offset_ = offset;
    length_ = length;
}
sp<MetaData> MediaBuffer::meta_data() { return sp<MetaData>(meta_); }

// One sp<IOMX>, which the caller lets go of itself.
class OMXClient {
public:
    OMXClient();
    status_t connect();

private:
    void* service_ = nullptr;
};
static_assert(sizeof(OMXClient) == 4);
OMXClient::OMXClient() {}
status_t OMXClient::connect() { return kNoInit; }

// Starts with the native buffer every Android version has: magic, version, four
// spare words, and the two functions that count its references.
class GraphicBuffer {
public:
    GraphicBuffer(unsigned int width, unsigned int height, int format, unsigned int usage);
    status_t initCheck() const;
    status_t unlock();
    void* getNativeBuffer() const;

private:
    static void Nothing(void*) {}
    uint32_t words_[6];
    void (*acquire_)(void*);
    void (*release_)(void*);
};
GraphicBuffer::GraphicBuffer(unsigned int, unsigned int, int, unsigned int)
    : words_{}, acquire_(Nothing), release_(Nothing) {}
status_t GraphicBuffer::initCheck() const { return kNoInit; }
status_t GraphicBuffer::unlock() { return kNoInit; }
void* GraphicBuffer::getNativeBuffer() const { return const_cast<GraphicBuffer*>(this); }

// Android's public pixel formats (PixelFormat.java).
int bitsPerPixel(int format) {
    switch (format) {
        case 1:  // RGBA_8888
        case 2:  // RGBX_8888
        case 5:  // BGRA_8888
            return 32;
        case 3:  // RGB_888
            return 24;
        case 4:  // RGB_565
        case 6:  // RGBA_5551
        case 7:  // RGBA_4444
            return 16;
        default: return -22;
    }
}

extern const char* MEDIA_MIMETYPE_AUDIO_AAC;
const char* MEDIA_MIMETYPE_AUDIO_AAC = "audio/mp4a-latm";

}  // namespace android

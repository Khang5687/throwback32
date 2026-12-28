// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Direct buffers (runtime/src/jni/jni_bridge.cpp). On a device Java and native
// code see one memory. Here the guest cannot address Java's, so the bridge
// keeps a copy and carries the changes over whenever control passes between
// the two. For any order of Java's writes, the guest's writes and calls each
// way, both sides read what a single memory would hold.
#include "jni_java.h"
#include "property.h"

#include <algorithm>

using namespace fakejava;

namespace {

Guest* g_guest;

// java.nio.NIOAccess.getBasePointer, which a library's own GLES glue asks for
// the address of a buffer's position.
std::uint32_t g_nio_class;
std::uint32_t g_nio_method;
std::uint32_t g_nio_field;
std::uint32_t g_position;
std::function<void()> g_in_nio;

struct Memory {
    std::vector<std::uint8_t> bytes;  // Java's
    std::vector<std::uint8_t> want;   // what a single memory would hold
    bool external = false;            // a camera's or a file's, no Java array
    bool freed = false;
    std::uint32_t writer = 0;         // the guest pointer written through since the last call
};

struct View {
    Object* buffer = nullptr;
    std::size_t memory = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t pointer = 0;  // where the guest has it, once it asked
    bool fresh = false;         // asked for since the last call
};

struct World {
    prop::Random& random;
    bool external;
    bool collects;
    bool java_writes;
    bool shares;  // several buffers over one memory
    bool slices;  // also over a part of it
    std::vector<Memory> memories{};
    std::vector<View> views{};
    std::string wrong{};
    int depth = 0;

    void Fill(std::vector<std::uint8_t>& bytes, std::uint32_t from, std::uint32_t size) {
        for (std::uint32_t i = 0; i < size; ++i) {
            bytes[from + i] = static_cast<std::uint8_t>(random.Below(256));
        }
    }

    void AddMemory() {
        Memory memory;
        memory.bytes.resize(8 * (1 + random.Below(random.Chance(10) ? 1500 : 30)));
        memory.external = external;
        Fill(memory.bytes, 0, static_cast<std::uint32_t>(memory.bytes.size()));
        memory.want = memory.bytes;
        memories.push_back(std::move(memory));
        AddView(memories.size() - 1, true);
    }

    // A buffer over a memory: the whole of it, a slice, or an asIntBuffer().
    void AddView(std::size_t at, bool whole) {
        static const std::vector<std::pair<const char*, std::uint32_t>> kinds = {
            {"java/nio/DirectByteBuffer", 1},      {"java/nio/ByteBufferAsShortBuffer", 2},
            {"java/nio/ByteBufferAsIntBuffer", 4}, {"java/nio/ByteBufferAsFloatBuffer", 4},
            {"java/nio/ByteBufferAsCharBuffer", 2}, {"java/nio/ByteBufferAsDoubleBuffer", 8},
            {"java/nio/ByteBufferAsLongBuffer", 8}};
        Memory& memory = memories[at];
        const bool bytes = external || random.Chance(60);
        const auto [type, width] = bytes ? kinds[0] : random.Pick(kinds);
        const auto units = static_cast<std::uint32_t>(memory.bytes.size() / 8);
        View view;
        view.memory = at;
        if (slices && !whole && random.Chance(60)) {
            const std::uint32_t first = random.Below(units);
            view.offset = first * 8;
            view.size = (1 + random.Below(units - first)) * 8;
        } else {
            view.size = units * 8;
        }
        view.buffer = J().New(type);
        view.buffer->address = memory.bytes.data() + view.offset;
        view.buffer->capacity = view.size / width;
        view.buffer->byte_buffer = width == 1;
        view.buffer->has_array = !external;
        views.push_back(view);
    }

    View* PickView(bool known) {
        std::vector<std::size_t> usable;
        for (std::size_t i = 0; i < views.size(); ++i) {
            const Memory& memory = memories[views[i].memory];
            // Copies of overlapping buffers meet at the next call, so between
            // two calls the guest works through one of them.
            if (!views[i].buffer->collected && !memory.freed &&
                (!known || (views[i].pointer != 0 && (!external || views[i].fresh) &&
                            (memory.writer == 0 || memory.writer == views[i].pointer)))) {
                usable.push_back(i);
            }
        }
        return usable.empty() ? nullptr : &views[random.Pick(usable)];
    }

    std::string Name(const View& view) {
        return std::string(view.buffer->type).substr(9) + " " + std::to_string(view.offset) + "+" +
               std::to_string(view.size) + " of " + std::to_string(memories[view.memory].bytes.size());
    }

    void JavaLooks(const char* when) {
        for (Memory& memory : memories) {
            memory.writer = 0;
            for (std::size_t i = 0; i < memory.want.size() && wrong.empty(); ++i) {
                if (memory.bytes[i] != memory.want[i]) {
                    wrong = std::string(when) + " byte " + std::to_string(i) + " of " + std::to_string(memory.want.size()) +
                            (memory.freed ? " in memory Java took back" : "") + " is " + std::to_string(memory.bytes[i]) +
                            " in Java, not " + std::to_string(memory.want[i]);
                }
            }
        }
        for (View& view : views) {
            view.fresh = false;
        }
    }

    void JavaWrites() {
        if (!java_writes) {
            return;
        }
        for (std::uint32_t i = random.Below(3); i != 0; --i) {
            Memory& memory = memories[random.Below(static_cast<std::uint32_t>(memories.size()))];
            const auto size = static_cast<std::uint32_t>(memory.bytes.size());
            const std::uint32_t from = random.Below(size);
            const std::uint32_t count = 1 + random.Below(size - from);
            Fill(memory.bytes, from, count);
            std::copy_n(memory.bytes.begin() + from, count, memory.want.begin() + from);
        }
    }

    void Collect() {
        for (View& view : views) {
            if (random.Chance(50) && view.buffer->strong == 0) {
                view.buffer->collected = true;
            }
        }
        for (std::size_t i = 0; i < memories.size(); ++i) {
            const bool used = std::any_of(views.begin(), views.end(), [&](const View& view) {
                return view.memory == i && !view.buffer->collected;
            });
            if (!used && !memories[i].freed) {
                // Something else of Java's lives there now.
                memories[i].freed = true;
                Fill(memories[i].bytes, 0, static_cast<std::uint32_t>(memories[i].bytes.size()));
                memories[i].want = memories[i].bytes;
            }
        }
    }

    void GuestReads(const View& view, const char* how) {
        const Memory& memory = memories[view.memory];
        const auto* const got = reinterpret_cast<const std::uint8_t*>(g_guest->arena().Ptr(view.pointer));
        for (std::uint32_t i = 0; i < view.size && wrong.empty(); ++i) {
            if (got[i] != memory.want[view.offset + i]) {
                wrong = "the guest reads byte " + std::to_string(i) + " of " + Name(view) + how + " as " +
                        std::to_string(got[i]) + ", not " + std::to_string(memory.want[view.offset + i]);
            }
        }
    }

    void NativeStep() {
        const std::uint32_t what = random.Below(100);
        if (what < 40) {
            View* const view = PickView(false);
            if (view == nullptr || (memories[view->memory].writer != 0 && memories[view->memory].writer != view->pointer)) {
                return;
            }
            const std::uint32_t handle = g_guest->Handle(view->buffer);
            std::uint32_t pointer = 0;
            if (random.Chance(25)) {
                g_position = random.Below(view->size);
                g_in_nio = [this] { JavaLooks("in NIOAccess"); };
                pointer = g_guest->Env(JNI_ENTRY(CallStaticLongMethod), {g_nio_class, g_nio_method, handle}).low - g_position;
            } else {
                pointer = g_guest->Env(JNI_ENTRY(GetDirectBufferAddress), {handle}).low;
            }
            if (!wrong.empty()) {
                return;
            }
            if (!g_guest->arena().IsMapped(pointer, view->size) || (view->pointer != 0 && pointer != view->pointer && !external)) {
                wrong = Name(*view) + (view->pointer == 0 ? " has no address in the guest" : " moved");
                return;
            }
            view->pointer = pointer;
            view->fresh = true;
            GuestReads(*view, "");
        } else if (what < 60) {
            if (const View* const view = PickView(true); view != nullptr) {
                GuestReads(*view, ", at its old address,");
            }
        } else if (what < 85) {
            if (const View* const view = PickView(true); view != nullptr) {
                Memory& memory = memories[view->memory];
                const std::uint32_t from = random.Below(view->size);
                const std::uint32_t count = 1 + random.Below(view->size - from);
                Fill(memory.want, view->offset + from, count);
                std::copy_n(memory.want.begin() + view->offset + from, count,
                            reinterpret_cast<std::uint8_t*>(g_guest->arena().Ptr(view->pointer)) + from);
                memory.writer = view->pointer;
            }
        } else if (random.Chance(30)) {
            // Another Java thread fills a buffer and says so in a static field;
            // the guest says the same way that it is done with one.
            const bool reads = random.Chance(50);
            const bool quiet = std::all_of(memories.begin(), memories.end(),
                                           [](const Memory& memory) { return memory.writer == 0; });
            if (reads && quiet && !external) {
                JavaWrites();
            }
            if (reads) {
                g_guest->Env(JNI_ENTRY(GetStaticIntField), {g_nio_class, g_nio_field});
            } else {
                g_guest->Env(JNI_ENTRY(SetStaticIntField), {g_nio_class, g_nio_field, 1});
            }
            JavaLooks(reads ? "after a static field was read" : "after a static field was set");
        } else if (depth < 2) {
            ++depth;
            g_guest->InJava([this] { JavaTurn("in a Java method"); });
            --depth;
        }
    }

    void JavaTurn(const char* when) {
        JavaLooks(when);
        JavaWrites();
        if (collects && random.Chance(30)) {
            Collect();
        }
        if (random.Chance(20)) {
            AddMemory();
        } else if (shares && random.Chance(30)) {
            const std::uint32_t at = random.Below(static_cast<std::uint32_t>(memories.size()));
            if (!memories[at].freed) {
                AddView(at, false);
            }
        }
        if (depth < 2 && random.Chance(50)) {
            ++depth;
            CallNative();
            --depth;
        }
    }

    void CallNative() {
        g_guest->InNative([this] {
            for (std::uint32_t i = random.Below(10); i != 0 && wrong.empty(); --i) {
                NativeStep();
            }
        });
        JavaLooks("after a native method");
    }
};

std::size_t Mirrors() {
    return std::strtoull(g_guest->jni.MemoryNote().c_str() + std::strlen("mirrors="), nullptr, 10);
}

std::string Buffers(World world) {
    world.AddMemory();
    for (std::uint32_t i = 0; i < 8 && world.wrong.empty(); ++i) {
        world.JavaTurn("between native methods");
        world.CallNative();
    }
    // Every buffer goes, and the next call drops what was kept for it.
    for (int round = 0; round < 2; ++round) {
        for (View& view : world.views) {
            view.buffer->collected = view.buffer->collected || view.buffer->strong == 0;
        }
        g_guest->InNative([] {});
    }
    if (!world.wrong.empty()) {
        return world.wrong;
    }
    // The bridge keeps one weak reference for each native method (IsBound).
    if (Mirrors() != 0 || J().live['W'] != static_cast<int>(J().natives.size())) {
        return std::to_string(Mirrors()) + " copies are kept for collected buffers";
    }
    return J().misuse;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // writing into freed memory may end the program
    g_guest = new Guest;
    g_guest->Run([] {
        Class* const nio = J().ClassOf("java/nio/NIOAccess");
        J().AddMethod(nio, "getBasePointer", "(Ljava/nio/Buffer;)J", true)->run = [](Object*, const jvalue* arguments) {
            g_in_nio();
            jvalue answer{};
            answer.j = static_cast<jlong>(reinterpret_cast<std::uintptr_t>(J().Get(arguments[0].l, "NIOAccess")->address)) +
                       g_position;
            return answer;
        };
        g_guest->WriteBytes(Guest::kMemory, "getBasePointer", 15);
        g_guest->WriteBytes(Guest::kMemory + 16, "(Ljava/nio/Buffer;)J", 21);
        g_nio_class = g_guest->Env(JNI_ENTRY(NewGlobalRef), {g_guest->Handle(nio->object)}).low;
        g_nio_method =
            g_guest->Env(JNI_ENTRY(GetStaticMethodID), {g_nio_class, Guest::kMemory, Guest::kMemory + 16}).low;
        nio->fields.push_back(Field{"ready", "I", true});
        g_guest->WriteBytes(Guest::kMemory, "ready", 6);
        g_guest->WriteBytes(Guest::kMemory + 16, "I", 2);
        g_nio_field =
            g_guest->Env(JNI_ENTRY(GetStaticFieldID), {g_nio_class, Guest::kMemory, Guest::kMemory + 16}).low;
        Check("Java sees what the guest writes into its buffers", 300,
              [](prop::Random& random) { return Buffers({random, false, false, false, false, false}); });
        Check("a collected buffer's memory is left alone", 300,
              [](prop::Random& random) { return Buffers({random, false, true, false, false, false}); });
        Check("an address is good while a buffer over it lives", 300,
              [](prop::Random& random) { return Buffers({random, false, true, false, true, false}); });
        Check("memory lent to Java gets each write once", 300,
              [](prop::Random& random) { return Buffers({random, true, true, true, true, false}); });
        Check("a direct buffer is one memory for both sides", 400,
              [](prop::Random& random) { return Buffers({random, false, true, true, true, true}); });
    });
    std::fflush(stdout);
    std::_Exit(prop::Finish());  // the container's threads are still parked
}

// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The handles a guest holds for Java objects (runtime/src/jni/jni_bridge.cpp).
// A list of every handle handed out, with its object, says what each one must
// name: a local one until it is deleted, its frame is popped or its native
// method returns, a global or weak one until it is deleted. Java's side counts
// its references, so one kept too long shows as well as one lost.
#include "jni_java.h"
#include "property.h"

#include <atomic>
#include <cstdlib>
#include <new>
#include <set>
#include <thread>

using namespace fakejava;

// The largest block that the thread which counts asked for since it was set to
// 0: the runtime's own threads, such as those that translate ahead, make tables
// that are none of the references. The address sanitizer has its own allocator,
// and the rule that reads this holds there.
static std::atomic<std::size_t> g_largest_block{0};
static thread_local bool t_counts = false;

#ifndef __SANITIZE_ADDRESS__
void* operator new(std::size_t size) {
    if (t_counts && size > g_largest_block.load(std::memory_order_relaxed)) {
        g_largest_block.store(size, std::memory_order_relaxed);
    }
    if (void* const block = std::malloc(size)) {
        return block;
    }
    throw std::bad_alloc();
}
void operator delete(void* block) noexcept { std::free(block); }
void operator delete(void* block, std::size_t) noexcept { std::free(block); }
#endif

namespace {

Guest* g_guest;

constexpr int kKeptDeletes = 64;

struct Handle {
    std::uint32_t id = 0;
    Object* object = nullptr;
    char kind = 'L';
    std::size_t frame = 0;   // where it was made, then where it was deleted
    bool live = true;
    bool kept = false;       // deleted, but its frame still runs
    int newer_deletes = 0;
};

struct Script {
    prop::Random& random;
    std::vector<Handle> handles;
    std::set<std::uint32_t> issued;
    // Frame 0 is the guest thread's own loop; `natives` are the frames a
    // native method started.
    std::size_t frame = 0;
    std::vector<std::size_t> natives;
    std::string wrong;
    int depth = 0;
    int calls = 0;
    // Whether a native method called from inside another one may answer an
    // object when the other one does, too.
    bool nested_answers = false;
    int answers = 0;
    // Whether a native method may return with a frame of its own still pushed.
    bool leaves_frames = false;

    explicit Script(prop::Random& source) : random(source) {}

    Guest& guest() { return *g_guest; }

    void Add(std::uint32_t id, Object* object, char kind) {
        if (id == 0) {
            wrong = "a call answered no handle";
            return;
        }
        if (!issued.insert(id).second) {
            // Handles are given out again only after 65,536 newer ones were
            // freed; a script is far shorter.
            wrong = "handle " + std::to_string(id) + " was handed out twice";
            return;
        }
        Handle made;
        made.id = id;
        made.object = object;
        made.kind = kind;
        made.frame = frame;
        handles.push_back(made);
    }

    Handle* PickLive(const char* kinds) {
        std::vector<std::size_t> live;
        for (std::size_t i = 0; i < handles.size(); ++i) {
            if (handles[i].live && std::strchr(kinds, handles[i].kind) != nullptr) {
                live.push_back(i);
            }
        }
        return live.empty() ? nullptr : &handles[random.Pick(live)];
    }

    void EndFrame(std::size_t base) {
        for (Handle& handle : handles) {
            if (handle.kind == 'L' && handle.live && handle.frame >= base) {
                handle.live = false;
            }
        }
        frame = base - 1;
        for (Handle& handle : handles) {
            handle.kept = handle.kept && handle.frame < base;
        }
    }

    // What every handle of the script names now.
    void Look() {
        if (!wrong.empty()) {
            return;
        }
        for (const Handle& handle : handles) {
            const jobject reference = guest().jni.ResolveGuestObject(handle.id);
            Object* const object = reference == nullptr ? nullptr : J().Get(reference, "the guest's handle");
            const std::string about = std::string("handle ") + std::to_string(handle.id) + " (" + handle.kind + ") ";
            if (handle.live || (handle.kept && handle.newer_deletes < kKeptDeletes)) {
                if (object != (handle.object->collected ? nullptr : handle.object)) {
                    wrong = about + (object == nullptr ? "lost its object" : "names another object") +
                            (handle.live ? "" : " before its frame ended");
                    return;
                }
            } else if (object != nullptr && object != handle.object) {
                wrong = about + "was freed and names another object";
                return;
            }
        }
        if (wrong.empty()) {
            wrong = J().misuse;
        }
    }

    void Delete(Handle& handle) {
        static const std::map<char, std::size_t> entries = {{'L', JNI_ENTRY(DeleteLocalRef)},
                                                            {'G', JNI_ENTRY(DeleteGlobalRef)},
                                                            {'W', JNI_ENTRY(DeleteWeakGlobalRef)}};
        guest().Env(entries.at(handle.kind), {handle.id});
        for (Handle& other : handles) {
            other.newer_deletes += other.kept ? 1 : 0;
        }
        handle.live = false;
        handle.kept = frame > 0;
        handle.frame = frame;
        handle.newer_deletes = 0;
    }

    void Step() {
        Java& java = J();
        const std::uint32_t what = random.Below(100);
        // An exception the guest left pending stays the same over every call
        // JNI allows with one.
        const bool throwing = what < 45 && random.Chance(15);
        if (throwing) {
            java.Throw("a/Exception");
        }
        Object* const thrown = java.pending;
        if (what < 25) {
            Handle* const handle = PickLive("LGW");
            if (handle != nullptr) {
                Delete(*handle);
            }
        } else if (what < 35) {
            guest().Env(JNI_ENTRY(PushLocalFrame), {16});
            ++frame;
        } else if (what < 45) {
            const std::size_t base = natives.empty() ? 0 : natives.back();
            if (frame > base) {
                Handle* const keep = random.Chance(70) ? PickLive("LGW") : nullptr;
                Object* const object = keep != nullptr && !keep->object->collected ? keep->object : nullptr;
                const std::uint32_t id = guest().Env(JNI_ENTRY(PopLocalFrame), {keep != nullptr ? keep->id : 0}).low;
                EndFrame(frame);
                if (object != nullptr) {
                    Add(id, object, 'L');
                } else if (id != 0) {
                    wrong = "PopLocalFrame(null) answered a handle";
                }
            }
        } else if (what < 48) {
            // An object the platform hands over once, for good.
            Object* const object = java.New("a/Activity");
            const jobject reference = java.Refer(object, 'F');
            const std::uint32_t id = guest().jni.KeepObject(&g_env, reference);
            java.Forget(Java::Ref(reference));
            Add(id, object, 'G');
        } else if (what < 58) {
            guest().WriteBytes(Guest::kMemory, "text", 5);
            const std::uint32_t id = guest().Env(JNI_ENTRY(NewStringUTF), {Guest::kMemory}).low;
            Add(id, &java.objects.back(), 'L');
        } else if (what < 80) {
            const Handle* const from = PickLive("LGW");
            if (from != nullptr) {
                static const std::vector<std::pair<std::size_t, char>> entries = {
                    {JNI_ENTRY(NewLocalRef), 'L'}, {JNI_ENTRY(NewGlobalRef), 'G'}, {JNI_ENTRY(NewWeakGlobalRef), 'W'}};
                const auto [entry, kind] = random.Pick(entries);
                Object* const object = from->object;
                const std::uint32_t id = guest().Env(entry, {from->id}).low;
                if (object->collected && kind != 'W') {
                    if (id != 0) {
                        wrong = "a collected object got a new reference";
                    }
                } else if (id != 0 || !object->collected) {
                    Add(id, object, kind);
                }
            }
        } else if (what < 88) {
            const Handle* const a = PickLive("LGW");
            const Handle* const b = random.Chance(30) ? nullptr : PickLive("LGW");
            if (a != nullptr) {
                Object* const left = a->object->collected ? nullptr : a->object;
                Object* const right = b == nullptr || b->object->collected ? nullptr : b->object;
                const std::uint32_t same = guest().Env(JNI_ENTRY(IsSameObject), {a->id, b != nullptr ? b->id : 0}).low;
                const std::uint32_t type = guest().Env(JNI_ENTRY(GetObjectRefType), {a->id}).low;
                if ((same != 0) != (left == right)) {
                    wrong = "IsSameObject is wrong";
                } else if (type != (a->kind == 'L' ? 1u : a->kind == 'G' ? 2u : 3u)) {
                    wrong = std::string("GetObjectRefType says ") + std::to_string(type) + " for kind " + a->kind;
                }
            }
        } else if (what < 92) {
            // The collector takes what only weak references name.
            for (const Handle& handle : handles) {
                if (handle.object->strong == 0) {
                    handle.object->collected = true;
                }
            }
        } else if (depth < 3 && calls < 6) {
            CallJava();
        }
        if (throwing) {
            if (java.pending != thrown) {
                wrong = "a call that may run with an exception pending changed it";
            }
            java.pending = nullptr;
        }
        Look();
    }

    void Steps(std::uint32_t count) {
        for (std::uint32_t i = 0; i < count && wrong.empty(); ++i) {
            Step();
        }
    }

    // The guest calls a Java method that calls a native method.
    void CallJava() {
        guest().InJava([this] { CallNative(); });
    }

    void CallNative() {
        Java& java = J();
        static const void* code = nullptr;
        const char* const signature = "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;";
        if (code == nullptr) {
            const std::uint32_t type = guest().Handle(java.ClassOf("a/Script")->object);
            java.AddMethod(java.ClassOf("a/Script"), "native", signature, false, true);
            guest().WriteBytes(Guest::kMemory + 64, "native", 7);
            guest().WriteBytes(Guest::kMemory + 80, signature, std::strlen(signature) + 1);
            guest().Write(Guest::kMemory, Guest::kMemory + 64);
            guest().Write(Guest::kMemory + 4, Guest::kMemory + 80);
            guest().Write(Guest::kMemory + 8, Guest::kCode);
            guest().Env(JNI_ENTRY(RegisterNatives), {type, Guest::kMemory, 1});
            guest().Env(JNI_ENTRY(DeleteLocalRef), {type});
            code = java.natives["a/Script.native" + std::string(signature)];
        }
        ++depth;
        ++calls;
        NativeCall call;
        std::vector<jobject> given;
        for (int i = 0; i < 3; ++i) {
            const Handle* const known = random.Chance(50) ? PickLive("LG") : nullptr;
            given.push_back(java.Refer(known != nullptr ? known->object : java.New("a/Argument"), 'F'));
            call.x[i + 1] = reinterpret_cast<std::uint64_t>(given.back());
        }
        guest().Write(Guest::kCount, 0);
        const std::size_t outer = frame;
        const int answers_before = answers;
        Object* answer = nullptr;
        const std::function<void()> saved = guest().body;
        guest().body = [&] {
            ++frame;
            natives.push_back(frame);
            for (std::uint32_t i = 0; i < 3; ++i) {
                Add(guest().Read(Guest::kReceived + 4 + i * 4), Java::Ref(given[i])->object, 'L');
            }
            Look();
            Steps(random.Below(25));
            // A guest may return with a frame still pushed; it ends as well.
            const bool forgets = leaves_frames && random.Chance(40);
            while (!forgets && frame > natives.back() && wrong.empty()) {
                guest().Env(JNI_ENTRY(PopLocalFrame), {0});
                EndFrame(frame);
            }
            const bool may_answer = nested_answers || answers == answers_before;
            Handle* const chosen = may_answer && random.Chance(80) ? PickLive("LG") : nullptr;
            answers += chosen != nullptr ? 1 : 0;
            answer = chosen != nullptr ? chosen->object : nullptr;
            guest().SetAnswer(chosen != nullptr ? chosen->id : 0);
            if (chosen != nullptr && random.Chance(30)) {
                // Unity's proxy deletes what it returns and gets away with it.
                Delete(*chosen);
            }
        };
        RunTrampoline(code, call);
        guest().body = saved;
        natives.pop_back();
        EndFrame(outer + 1);
        if (!wrong.empty()) {
            --depth;
            return;
        }
        const auto got = reinterpret_cast<jobject>(call.result);
        if (java.Get(got, "Java, given a native's answer,") != answer || !call.broke.empty()) {
            wrong = "Java got the wrong object from a native method" + call.broke;
        }
        for (const jobject reference : given) {
            if (Java::Ref(reference)->live) {
                java.Forget(Java::Ref(reference));
            } else {
                wrong = "a reference of Java's own frame was deleted";
            }
        }
        --depth;
    }
};

std::string HandlesNameTheirObjects(prop::Random& random, bool nested_answers, bool leaves_frames) {
    Java& java = J();
    Script script(random);
    script.nested_answers = nested_answers;
    script.leaves_frames = leaves_frames;
    // An empty native method: the last one's answer goes with it.
    g_guest->InJava([] { g_guest->InNative([] {}); });
    g_guest->jni.ReleaseThreadReferences();
    const int globals = java.live['G'];
    const int locals = java.live['L'];
    script.Steps(10 + random.Below(60));
    while (script.frame > 0 && script.wrong.empty()) {
        g_guest->Env(JNI_ENTRY(PopLocalFrame), {0});
        script.EndFrame(script.frame);
    }
    // A thread that ends gives back the local ones itself.
    const bool thread_ends = random.Chance(50);
    for (Handle& handle : script.handles) {
        if (handle.live && script.wrong.empty() && !(thread_ends && handle.kind == 'L')) {
            script.Delete(handle);
        }
    }
    if (thread_ends) {
        g_guest->jni.ReleaseThreadReferences();
    }
    g_guest->InNative([] {});
    const int weaks = static_cast<int>(java.natives.size());  // the bridge keeps one for each (IsBound)
    if (script.wrong.empty() &&
        (java.live['G'] != globals || java.live['L'] != locals || java.live['W'] != weaks)) {
        return "all handles are gone and Java still has " + std::to_string(java.live['G'] - globals) + " global, " +
               std::to_string(java.live['L'] - locals) + " local and " + std::to_string(java.live['W'] - weaks) +
               " weak references";
    }
    return script.wrong;
}

// A guest thread that never returns to Java and never deletes a local
// reference: the ones it keeps using and the ones it just made stay good, and
// the rest does not pile up until Java's table (51,200) or heap is full.
std::string ForgottenLocals(prop::Random& random, bool large, bool uses) {
    Java& java = J();
    Guest& guest = *g_guest;
    const int globals = java.live['G'];
    std::vector<std::pair<std::uint32_t, Object*>> all;
    std::vector<std::pair<std::uint32_t, Object*>> used;
    const std::uint32_t count = large ? 9000 : 30000;
    const std::uint32_t length = 16384;
    int most = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t id = 0;
        if (large) {
            id = guest.Env(JNI_ENTRY(NewByteArray), {length}).low;
        } else {
            guest.WriteBytes(Guest::kMemory, "text", 5);
            id = guest.Env(JNI_ENTRY(NewStringUTF), {Guest::kMemory}).low;
        }
        all.emplace_back(id, &java.objects.back());
        if (uses && used.size() < 50 && random.Below(count / 100) == 0) {
            used.push_back(all.back());
        }
        most = std::max(most, java.live['G'] - globals);
        if (i % 200 == 0 || i + 1 == count) {
            for (const auto& [kept, object] : used) {
                if (guest.Behind(kept) != object) {
                    return "reference " + std::to_string(kept) + ", in use all the time, was dropped";
                }
            }
            const std::size_t recent = std::min<std::size_t>(all.size(), 200);
            for (std::size_t j = all.size() - recent; j < all.size(); ++j) {
                if (guest.Behind(all[j].first) != all[j].second) {
                    return "a reference made " + std::to_string(all.size() - j) + " calls ago was dropped";
                }
            }
        }
    }
    guest.jni.ReleaseThreadReferences();
    const int limit = large ? static_cast<int>(100 * 1024 * 1024 / length) : 25000;
    if (most > limit) {
        return std::to_string(most) + (large ? " arrays of 16 KiB" : " references") + " were alive at once";
    }
    return java.live['G'] > globals ? "not all were freed" : java.misuse;
}

std::size_t Note(const char* name) {
    const std::string note = g_guest->jni.MemoryNote();
    const std::size_t at = note.find(std::string(" ") + name + "=");
    return at == std::string::npos ? 0 : std::strtoull(note.c_str() + at + std::strlen(name) + 2, nullptr, 10);
}

// A game that makes and frees a handle per call for hours: no handle comes
// back before 65,536 newer ones were freed, and the bridge's lists stay short.
std::string HandlesForHours(prop::Random& random) {
    Guest& guest = *g_guest;
    std::vector<std::uint32_t> last_freed(400000, 0);
    std::uint32_t frees = 0;
    std::vector<std::uint32_t> held;
    const std::uint32_t text = guest.Handle(J().NewString("text"));
    for (int i = 0; i < 150000; ++i) {
        if (held.size() < 20 || random.Chance(50)) {
            const std::uint32_t id = guest.Env(JNI_ENTRY(NewLocalRef), {text}).low;
            if (id == 0 || id >= last_freed.size()) {
                return "handle " + std::to_string(id) + " after " + std::to_string(frees) + " frees";
            }
            if (last_freed[id] != 0 && frees - last_freed[id] < 65536) {
                return "handle " + std::to_string(id) + " came back after " + std::to_string(frees - last_freed[id]) +
                       " newer frees";
            }
            held.push_back(id);
        } else {
            const std::uint32_t at = random.Below(static_cast<std::uint32_t>(held.size()));
            std::swap(held[at], held.back());
            guest.Env(JNI_ENTRY(DeleteLocalRef), {held.back()});
            last_freed[held.back()] = ++frees;
            held.pop_back();
        }
    }
    for (const std::uint32_t id : held) {
        guest.Env(JNI_ENTRY(DeleteLocalRef), {id});
    }
    guest.Env(JNI_ENTRY(DeleteLocalRef), {text});
    const std::size_t slots = Note("ref_slots");
    const std::size_t listed = Note("local_list");
    if (slots > 200000 || listed > 70000) {
        return "the table has " + std::to_string(slots) + " slots and the list " + std::to_string(listed);
    }
    return J().misuse;
}

// Two threads at once: one makes references, so the table of them grows, the
// other names its own old ones. The table's entries must not move under it.
std::string NamesWhileTableGrows(prop::Random& random) {
    Guest& guest = *g_guest;
    std::vector<std::pair<std::uint32_t, jobject>> known;
    std::vector<std::uint32_t> made;
    const std::uint32_t text = guest.Handle(J().NewString("text"));
    const auto make = [&] { made.push_back(guest.Env(JNI_ENTRY(NewGlobalRef), {text}).low); };
    for (std::uint32_t i = 200 + random.Below(200); i != 0; --i) {
        make();
        known.emplace_back(made.back(), guest.jni.ResolveGuestObject(made.back()));
    }
    std::atomic<bool> done{false};
    std::atomic<std::uint32_t> lost{0};
    std::thread reader([&] {
        while (!done.load(std::memory_order_relaxed)) {
            for (const auto& [id, reference] : known) {
                if (guest.jni.ResolveGuestObject(id) != reference) {
                    lost = id;
                }
            }
        }
    });
    for (int i = 0; i < 17000; ++i) {
        make();
    }
    done = true;
    reader.join();
    for (const std::uint32_t id : made) {
        guest.Env(JNI_ENTRY(DeleteGlobalRef), {id});
    }
    guest.Env(JNI_ENTRY(DeleteLocalRef), {text});
    return lost == 0 ? J().misuse : "handle " + std::to_string(lost.load()) + " named another object for a moment";
}

// An engine that runs its whole loop inside one native method makes and deletes
// global references for hours. Java's table (51,200) stays far from full, and
// the ones the engine kept are good after the method returns, also in slots
// that others were deleted from in the same method.
std::string DeletesInOneNative(prop::Random&) {
    Guest& guest = *g_guest;
    Java& java = J();
    const int globals = java.live['G'];
    std::vector<std::pair<std::uint32_t, Object*>> kept;
    int most = 0;
    guest.InJava([&] {
        guest.InNative([&] {
            const std::size_t count = std::max<std::size_t>(Note("ref_free"), 65536) + 16000;
            Object* object = nullptr;
            std::uint32_t local = 0;
            for (std::size_t i = 0; i < count; ++i) {
                if (i % 100 == 0) {
                    object = java.New("a/Kept");
                    local = guest.Handle(object);
                }
                const std::uint32_t id = guest.Env(JNI_ENTRY(NewGlobalRef), {local}).low;
                if (i % 100 == 50) {
                    kept.emplace_back(id, object);
                } else {
                    guest.Env(JNI_ENTRY(DeleteGlobalRef), {id});
                }
                most = std::max(most, java.live['G'] - globals);
            }
        });
    });
    if (most > 5000) {
        return std::to_string(most) + " references were alive at once";
    }
    for (const auto& [id, object] : kept) {
        if (guest.Behind(id) != object) {
            return "global reference " + std::to_string(id) + " lost its object when the native method returned";
        }
    }
    while (!kept.empty()) {
        guest.Env(JNI_ENTRY(DeleteGlobalRef), {kept.back().first});
        kept.pop_back();
    }
    return java.misuse;
}

// The same engine with local references: the bridge does not write down each one
// it ever made. The tests above made the tables as long as they get.
std::string OneNativeForHours(prop::Random&) {
    Guest& guest = *g_guest;
    std::size_t largest = 0;
    guest.InJava([&] {
        guest.InNative([&] {
            const std::uint32_t text = guest.Handle(J().NewString("text"));
            g_largest_block = 0;
            t_counts = true;
            for (int i = 0; i < 36000; ++i) {
                guest.Env(JNI_ENTRY(DeleteLocalRef), {guest.Env(JNI_ENTRY(NewLocalRef), {text}).low});
            }
            t_counts = false;
            largest = g_largest_block;
        });
    });
    if (largest > 1024 * 1024) {
        return "a list grew to " + std::to_string(largest / 1024) + " KiB with 1 reference alive";
    }
    return J().misuse;
}

}  // namespace

int main() {
    g_guest = new Guest;
    g_guest->Run([] {
        Check("a handle is good on one thread while another makes more", 1, NamesWhileTableGrows);
        Check("a native method that runs for hours deletes what it is told to", 1, DeletesInOneNative);
        Check("a handle names its object for as long as it should", 1500,
              [](prop::Random& random) { return HandlesNameTheirObjects(random, false, false); });
        Check("a native method inside another one leaves no reference", 300,
              [](prop::Random& random) { return HandlesNameTheirObjects(random, true, false); });
        Check("an answer outlives a frame the guest left pushed", 300,
              [](prop::Random& random) { return HandlesNameTheirObjects(random, false, true); });
        Check("local references the guest forgets do not pile up", 1,
              [](prop::Random& random) { return ForgottenLocals(random, false, false); });
        Check("large arrays the guest forgets do not fill the heap", 1,
              [](prop::Random& random) { return ForgottenLocals(random, true, false); });
        Check("local references in use are kept", 1,
              [](prop::Random& random) { return ForgottenLocals(random, false, true); });
        Check("large arrays in use are kept", 1,
              [](prop::Random& random) { return ForgottenLocals(random, true, true); });
        Check("a handle comes back late and the lists stay short", 1, HandlesForHours);
        Check("a native method that runs for hours keeps no list of dead references", 1, OneNativeForHours);
    });
    std::fflush(stdout);
    std::_Exit(prop::Finish());  // the container's threads are still parked
}

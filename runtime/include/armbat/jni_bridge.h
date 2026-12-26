// Modified for Throwback32: CallGuest runs a guest function on the calling thread (platform looper callbacks); LibraryEntryScope gives a guest JNI_OnLoad the platform's hidden-API access; GuestObject hands a platform call's Java result to the guest; BindExports binds the entry points of a library file loaded at run time; MemoryNote reports the direct-buffer mirrors for the once-a-minute memory line.
// Also: LibraryEntryScope takes the class loader the library is loaded for.
// Also: ShowThrough sends a guest's native show() of a Dialog or a Toast to the container; MakePendingThrough does it for the PendingIntent factories.
// Also: UseVm gives the bridge the Java VM before the archive's libraries open.
#pragma once

#include <jni.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "armbat/guest_container.h"

namespace armbat {

class GuestContainer;

// The two directions between the framework and the guest world.
//
// The Java part of an archive runs on the host runtime, but its native methods
// live in the archive's ARMv7 libraries. A host call into guest code arrives
// through a generated arm64 trampoline: one per method, because the runtime binds
// every native method to its own address. A guest call back into the framework
// goes through a JNIEnv table of guest stubs that trap into the host.
//
// The guest cannot hold a host pointer, and the tables make sure it never has to.
class JniBridge {
public:
    explicit JniBridge(GuestContainer& container);
    ~JniBridge();

    JniBridge(const JniBridge&) = delete;
    JniBridge& operator=(const JniBridge&) = delete;

    // Builds the guest-side JNIEnv and JavaVM tables and hooks the trap handler.
    bool Prepare(std::string* error);

    // Tells the bridge the process's Java VM. Before the archive's libraries
    // open: a constructor may ask for the VM (JNI_GetCreatedJavaVMs) and call
    // Java, which is up by then on a device too.
    void UseVm(JNIEnv* env);

    // Takes the archive's class loader, which BindExports and the guest's
    // FindClass look in, and binds the Java_* entry points of the libraries the
    // HLE loader mapped, as BindExports does.
    // Problems with individual classes are reported, not fatal: an archive may
    // carry code for SDKs the container does not have.
    std::string RegisterExports(JNIEnv* env, jobject loader);

    // Binds the Java_* entry points of one library file the guest's Java side
    // loaded (GuestContainer::OpenGuestFile), each as a native method of the
    // class it names. A method that has guest code already keeps it. Must follow
    // RegisterExports.
    std::string BindExports(JNIEnv* env, const std::vector<GuestContainer::GuestExport>& exports);

    // Sends a guest's native Dialog.show() and Toast.show() calls to the static
    // show(Dialog) and show(Toast) of `ui`, where the app also sends the calls
    // in the archive's dex (GuestUi): Google's native Play Games library shows
    // its "Get Google Play services" box from C++. A show() a class of the
    // archive's defines itself, and a nonvirtual call, stay as they are. Null
    // sends nothing. Goes for methods looked up from now on, so it comes before
    // any code of the archive.
    void ShowThrough(JNIEnv* env, jclass ui);

    // Sends a guest's native PendingIntent.getActivity, getActivities,
    // getBroadcast, getService and getForegroundService calls to the static
    // methods of the same name and signature of `maker`, where the app also
    // sends the calls in the archive's dex (GuestPendingIntents). A game
    // written in C# (Mono, Xamarin) makes all its Java calls from native code.
    // Null sends nothing. Same order as ShowThrough.
    void MakePendingThrough(JNIEnv* env, jclass maker);

    // "mirrors=N mirror_kib=K": the direct buffers copied into the arena,
    // for the container's once-a-minute memory line.
    std::string MemoryNote() const;

    // The JNIEnv a guest native method sees, and a JavaVM for JNI_OnLoad.
    std::uint32_t GuestEnv() const;
    std::uint32_t GuestVm() const;

    // The host environment, and the host reference behind a guest object handle.
    // Platform entry points that take a Java object receive one of these handles
    // -- ANativeWindow_fromSurface is the one every Java-based engine calls, and
    // without it the engine never gets a window to draw on -- so only the bridge
    // can turn it back into something the host can use.
    JNIEnv* HostEnvironment() const;
    jobject ResolveGuestObject(std::uint32_t handle) const;

    // A handle the guest keeps for the life of the process, handed over outside
    // any call: ANativeActivity.clazz is exactly one, because the platform
    // keeps a global reference to the activity and the archive calls back into
    // it from every thread long after the handover.
    std::uint32_t KeepObject(JNIEnv* env, jobject object);

    // A Java object a platform call answered (ANativeWindow_toSurface), as the
    // handle the guest gets from any JNI call: owned by the native call the
    // guest is in, or by its thread when it runs its own loop.
    std::uint32_t GuestObject(JNIEnv* env, jobject object);

    // Drops the local references this host thread made through the bridge. The
    // platform frees them when the thread detaches; a guest thread that runs its
    // own native loop never enters Java, so it has to ask.
    void ReleaseThreadReferences();

    // Drops a throwable the guest left pending before control goes back to the
    // Java half of the process. The guest's native entry points are called from
    // Java, so an exception it raises is still pending on this thread when the
    // entry point returns; CheckJNI ends the process at the first JNI call made
    // with one, and an entry point that has to answer with a value (a report
    // string, the result of a call) cannot make that call at all. `where` names
    // the entry point in the log.
    void DropGuestException(const char* where);

    // Runs a guest function on the calling thread and stores its r0: nested on
    // the thread's machine when it is a guest thread, on the context lent to it
    // when it is a platform thread. A platform callback the guest registered (a
    // looper source on the UI thread) has no other way into the guest. False
    // when every context is lent out.
    bool CallGuest(std::uint32_t entry, const std::vector<std::uint32_t>& args,
                   std::uint32_t* result);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// A guest thread that reached the framework was attached to the Java runtime by
// the first JNI call it made. A host thread that exits while attached leaves the
// runtime waiting for it, so the thread's last act is to detach.
void DetachHostThread();

// Marks the calling thread as running a guest library's JNI_OnLoad while it
// lives. On a device the platform calls the entry from Runtime.nativeLoad, a
// frame of the core platform, and the runtime checks every field and method
// lookup the entry makes against that frame; here the caller is the
// container's class loader, an application frame, and lookups of members the
// platform hides from applications are refused (JNA's Boolean.value). While a
// scope is open, a lookup the check refuses is made again from a native thread
// with no Java frames, which the runtime trusts as it trusts the platform's.
//
// `loader` is the class loader the library is loaded for, when it is known: the
// entry's FindClass asks it first, as the platform's does. An archive may load
// a library from a class of a loader it made itself, and the classes the entry
// names are then on that one (Netflix's libe272.so). A reference of the calling
// thread's, valid while the scope is open.
class LibraryEntryScope {
public:
    explicit LibraryEntryScope(jobject loader = nullptr);
    ~LibraryEntryScope();

    LibraryEntryScope(const LibraryEntryScope&) = delete;
    LibraryEntryScope& operator=(const LibraryEntryScope&) = delete;

private:
    jobject outer_;
};

// The bridge of the running container. There is one guest world per process, and
// a platform import that is handed a Java object has no other way to reach the
// tables that give the object meaning.
JniBridge* CurrentJniBridge();

}  // namespace armbat

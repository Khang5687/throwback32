// Modified for Throwback32: adds FindExport, which also opens libraries LoadApk deferred; LoadApk takes the split APKs of a split install; Apk() exposes the opened archive; OpenGuestFile and CallHere load an ARMv7 library file by path at run time; LateLibraryPath names the file of an archive library that is still closed after launch; IsArchiveCopy.
// Also: SetNativeLibraryDir (an installed app's library folder maps to the container's copies); StartNativeActivity takes the entry point's name; NativeWindow.
// Also: Boot starts the guest world before the archive is known; a native activity's saved state goes in with StartNativeActivity and comes out of SaveNativeState.
// Also: NotifyContentRect.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace armbat {

class A32Machine;
class Elf32Loader;
class GuestApk;
class GuestArena;
class GuestHeap;
class HleRegistry;
class DynamicLoader;
class JniBridge;

// One guest world for one application: the arena, the machine and the HLE
// subsystems that its libraries can reach while being mapped and initialized.
//
// The shell keeps one instance for the life of the process; the headless tool
// creates one per run. Nothing here is global, so both are honest users of the
// same class.
class GuestContainer {
public:
    GuestContainer();
    ~GuestContainer();

    GuestContainer(const GuestContainer&) = delete;
    GuestContainer& operator=(const GuestContainer&) = delete;

    // Reserves the arena and wires the heap, libc, stdio, pthreads, the kernel
    // and the dynamic loader. Idempotent.
    bool Start(std::string* error);
    bool Started() const;

    // Starts the container and boots the guest's libc and linker: the part of
    // LoadApk that needs no archive, for a caller that has time for it before
    // it knows one. LoadApk with the same `cache_dir` goes on from there. It may
    // run on a thread of its own; LoadApk's caller, who waits for it, then
    // becomes the guest's main thread. SetGuestStorage comes first.
    bool Boot(const std::string& cache_dir, std::string* error);

    // Maps every ARMv7 library of the APK, runs its initializers and returns the
    // report. `target_sdk` is the archive's targetSdkVersion, which the guest's
    // linker needs to enable the legacy behaviour the application was built
    // against. `error` explains the first library that could not be completed.
    // `split_paths` are the other APKs of a split install (an ABI config
    // split, asset packs); the base is `apk_path`.
    std::string LoadApk(const std::string& apk_path, const std::string& cache_dir,
                        std::uint32_t target_sdk, std::string* error,
                        const std::vector<std::string>& split_paths = {});

    // Whether LoadApk got as far as the archive's libraries. False when the
    // guest did not boot or the libraries could not be unpacked: the world has
    // none of them, and `error` said why. One library that would not open does
    // not make it false (LateLibraryPath).
    bool LibrariesLoaded() const;

    // The guest world, for the JNI bridge: it has to call into the mapped
    // libraries, resolve their exported JNI entry points and use the same HLE
    // table and heap the guest does.
    A32Machine& Machine();
    GuestArena& Arena();
    GuestHeap& Heap();
    HleRegistry& Imports();
    DynamicLoader& Modules();
    // Runs the JNI_OnLoad of the mapped library the archive's Java side is
    // loading, named as System.loadLibrary names it ("unity") or as the file
    // does ("libunity.so"). The platform calls the entry at that point, not at
    // map time: a library reads the Java state its own caller has set up by
    // then. Answers false when no entry is pending -- the library has none, or
    // it already ran -- and stores the version the entry returned otherwise.
    // It needs the archive's class loader, so it must follow RegisterExports.
    bool CallOnLoad(const std::string& library, std::uint32_t* version);

    Elf32Loader& Loader();
    JniBridge& Jni();
    // The archive LoadApk opened, or nullptr before it ran. The JNI bridge
    // reads native method signatures from its dex when reflection cannot.
    const GuestApk* Apk() const;

    // A Java_* entry point of a library the guest's own linker loaded. On the
    // bionic path the HLE loader's module list stays empty, so the JNI bridge
    // reads the entry points from here instead.
    struct GuestExport {
        std::string symbol;
        std::uint32_t address;
    };
    const std::vector<GuestExport>& BionicExports() const;

    // Runs a guest function on the calling platform thread and stores r0 in
    // `value`: nested on the guest machine this thread is already running
    // (guest code that called back into Java, which loads a library), else on
    // the guest context lent to the thread (RunOnGuestThread). False when no
    // context is available.
    bool CallHere(std::uint32_t function, std::uint32_t first, std::uint32_t second,
                  std::uint32_t* value);

    // An ARMv7 library file the guest's Java side loads by path at run time,
    // outside the archive's lib/ folder: Facebook's SoLoader unpacks a
    // superpack (assets/lib/libs.spk.xz) into its own folder and System.loads
    // each file there. The guest's linker opens the file on the calling
    // thread. A DT_NEEDED name the linker cannot find among the libraries it
    // already has is opened from the file's own folder first, the way
    // SoLoader's folder works on a device. `exports` are the file's Java_*
    // entry points with their guest addresses and `on_load` its JNI_OnLoad
    // (zero when it has none); binding the first and running the second is
    // the JNI side's part. Opening the same file again answers the same
    // handle, as dlopen does. False with `error` set when the file is not an
    // ARMv7 ELF library or the linker refuses it.
    struct GuestFile {
        std::uint32_t handle = 0;
        std::uint32_t on_load = 0;
        std::vector<GuestExport> exports;
    };
    bool OpenGuestFile(const std::string& path, GuestFile* out, std::string* error);

    // The file to open (OpenGuestFile) when the Java side loads an archive
    // library that is still closed, named as CallOnLoad takes it; empty when
    // CallOnLoad does the whole load. Closed after launch are:
    // - a library LoadApk could not open. A DT_NEEDED name nothing provided yet
    //   is the usual reason: Facebook's libterminate_handler_manager.so needs
    //   libdexload.so, which its SoLoader unpacks from a superpack only later.
    // - the libraries of an Apportable game that read what the Java side sets
    //   after it has loaded libv.so (The Blockheads).
    // It is the archive's own copy, except when `library` is the path of an
    // ARMv7 file with other content: a packed game puts the real library
    // elsewhere and loads that one. Ask before CallOnLoad.
    std::string LateLibraryPath(const std::string& library) const;

    // Whether the file at `path` is one of the archive's libraries, copied: the
    // same name and the same bytes. Loading it is loading that library.
    bool IsArchiveCopy(const std::string& path) const;

    // Whether a library of the archive LoadApk opened is linked against OpenGL or Vulkan: the archive draws its
    // own frames, as a game engine does, and does not leave them to Android's views.
    bool DrawsItself() const;

    // The address of an exported symbol of the libraries LoadApk opened on the
    // bionic path, as the guest's own dlsym answers it for each library in load
    // order; zero when none exports it. When none does, a library LoadApk
    // deferred whose own symbol table has the name is opened and asked. Headless runners
    // use it to call an entry point such as `main`; it runs the guest's dlopen
    // on the boot machine, so only the thread that called LoadApk may call it.
    std::uint32_t FindExport(const std::string& name);

    // Builds the guest's ANativeActivity and calls the archive's entry point,
    // `entry_name` (the platform's android.app.func_name, ANativeActivity_onCreate
    // unless the manifest names another). The activity's paths point into `data_path`.
    // `saved_state` is what SaveNativeState answered for the activity before it.
    std::string StartNativeActivity(const std::string& data_path,
                                    const std::string& entry_name = "ANativeActivity_onCreate",
                                    const std::vector<std::uint8_t>& saved_state = {});

    // The archive's onSaveInstanceState: the state it wants back when Android
    // makes its activity again. Empty when it saves none.
    std::vector<std::uint8_t> SaveNativeState();

    // The guest's own folders on the shared storage: the stand-ins for
    // /data/data/<package> and /sdcard/Android/obb/<package>, the package the
    // archive was built as, and the folder the guest sees as its /sdcard. Set
    // before LoadApk; both the kernel's path mapper and the native activity's
    // paths are built from them.
    void SetGuestStorage(const std::string& data_root, const std::string& obb_root,
                         const std::string& package_name, const std::string& shared_root);

    // The installer's folder for the archive's libraries (ApplicationInfo.nativeLibraryDir) when the
    // archive is an installed app. A guest that dlopens one of its libraries by that full path gets the
    // copy the container already loaded: the linker matches a path by file identity, so the installer's
    // file would be a second instance with its own globals (Firebase's JavaVM, set by JNI_OnLoad).
    void SetNativeLibraryDir(const std::string& dir);

    // The activity object the archive calls back into. ANativeActivity.clazz is
    // a global reference the platform makes before onCreate, and an archive that
    // forwards its own input to the Java side (Unity with
    // ForwardNativeEventsToDalvik) reads it on every touch.
    void SetActivityObject(std::uint32_t handle);

    // Delivers one ANativeActivity callback. `has_argument` says whether the
    // callback takes a second parameter (a window, an input queue, a rect).
    std::string NotifyNative(int index, std::uint32_t argument, bool has_argument);
    // onContentRectChanged: the part of the window nothing covers, in its own
    // pixels (left, top, right, bottom). A soft keyboard makes it smaller; the
    // window itself keeps its size.
    std::string NotifyContentRect(const std::array<std::int32_t, 4>& rect);

    // The host window behind the guest's surface: registered, then announced to
    // the archive as onNativeWindowCreated. Null announces its destruction.
    std::string SetNativeWindow(void* window);

    // The guest's handle of the window SetNativeWindow announced; zero when there is none.
    std::uint32_t NativeWindow() const;

    // The queue the archive reads its touches from. The platform hands it over
    // when the activity's window becomes active, not when a view is created:
    // an archive is free to install its own surface and never touch ours.
    std::string SetNativeInputQueue();

    // "libminecraftpe.so+0x12345 in SomeSymbol", for crash reports.
    std::string DescribeAddress(std::uint32_t address) const;

    // Runs a guest entry point that a platform thread reached, on a guest
    // context attached to that very thread, and returns its answer in `result`
    // (r0) and `result_high` (r1, the high half of a long). The thread is the
    // same one, so Java code the guest calls back into still runs on the thread
    // Android expects; what is lent to it is a guest stack and a guest TLS
    // block. False when no context is available, which leaves the call to the
    // caller.
    bool RunOnGuestThread(std::uint32_t entry, const std::vector<std::uint32_t>& args,
                          std::uint32_t* result, std::uint32_t* result_high);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace armbat

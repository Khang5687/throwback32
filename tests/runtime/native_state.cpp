// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-native-state <apk with libtb32_native_state.so> <cache-directory> [early]`
//
// A native activity's saved state, its answers to keys, and a guest booted by
// another thread (`early`, as the root module does it): the thread that loads
// the archive must still be the guest's main thread. Prints NATIVESTATE lines.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "armbat/guest_container.h"
#include "armbat/guest_input.h"

namespace {

struct Answer {
    std::uint64_t ticket;
    bool handled;
};
std::vector<Answer> g_answers;

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: tb32-native-state <apk> <cache-directory> [early]\n");
        return 2;
    }
    int fails = 0;
    const auto check = [&fails](const char* name, bool ok) {
        std::printf("NATIVESTATE %s %s\n", name, ok ? "PASS" : "FAIL");
        std::fflush(stdout);
        fails += ok ? 0 : 1;
    };

    armbat::GuestContainer container;
    std::string error;
    container.SetGuestStorage(std::string(argv[2]) + "/data", std::string(), "tb32.native.state",
                              std::string());
    if (argc > 3 && std::strcmp(argv[3], "early") == 0) {
        bool booted = false;
        std::thread([&] { booted = container.Boot(argv[2], &error); }).join();
        check("boots_on_another_thread", booted);
    } else if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 125;
    }
    container.LoadApk(argv[1], argv[2], 26, &error);
    const auto call = [&container](const char* name, std::uint32_t argument = 0) {
        const std::uint32_t entry = container.FindExport(name);
        std::uint32_t result = 0;
        if (entry == 0 || !container.CallHere(entry, argument, 0, &result)) {
            std::fprintf(stderr, "%s did not run\n", name);
            return -100;
        }
        return static_cast<std::int32_t>(result);
    };

    check("saves_nothing_before_onCreate", container.SaveNativeState().empty());
    check("no_content_rect_before_onCreate", container.NotifyContentRect({0, 0, 1, 1}).empty());
    container.StartNativeActivity(std::string());
    check("first_start_has_no_state", call("native_state_given") == 0);
    check("loading_thread_is_the_main_thread", call("native_state_main") == 1);
    container.SetNativeInputQueue();
    container.SetNativeInputQueue();
    check("queue_is_given_once", call("native_state_queues") == 1);
    // The soft keyboard covers the lower half.
    container.NotifyContentRect({3, 24, 1920, 540});
    check("content_rect_arrives", call("native_state_content", 0) == 3 && call("native_state_content", 1) == 24 &&
                                      call("native_state_content", 2) == 1920 &&
                                      call("native_state_content", 3) == 540);
    const std::vector<std::uint8_t> state = container.SaveNativeState();
    check("state_comes_out", std::string(state.begin(), state.end()) == "level7");
    container.StartNativeActivity(std::string(), "ANativeActivity_onCreate", state);
    check("state_goes_back_in", call("native_state_given") == 6);
    // Closed with Back and opened again in the same process.
    container.SetNativeInputQueue();
    check("next_activity_gets_its_queue", call("native_state_queues") == 2);

    armbat::GuestInputQueue& queue = armbat::GuestInputQueue::Instance();
    queue.SetAnswerHandler(
        [](std::uint64_t ticket, bool handled) { g_answers.push_back({ticket, handled}); });
    const auto press = [&queue](std::int32_t code, std::uint64_t ticket) {
        armbat::InputEvent event;
        event.type = 1;
        event.key_code = code;
        event.ticket = ticket;
        return queue.Push(std::move(event));
    };
#ifdef ARMBAT_HOST_BUILD
    // The PC build has no guest input calls (guest_android.cpp): the queue alone, taken as those calls take it.
    armbat::InputEvent taken;
    const int read_fd = queue.Attach();
    check("ticket_reaches_the_reader", press(4, 11) && queue.Pop(&taken) && taken.ticket == 11);
    queue.Answer(taken.ticket, false);
    check("refused_key_is_reported",
          g_answers.size() == 1 && g_answers[0].ticket == 11 && !g_answers[0].handled);
    check("no_ticket_no_answer", press(25, 0) && queue.Pop(&taken));
    queue.Answer(taken.ticket, false);
    const bool dropped = press(4, 13);
    queue.Detach(read_fd);
    check("dropped_key_counts_as_taken", dropped && g_answers.size() == 2 && g_answers[1].ticket == 13 &&
                                             g_answers[1].handled && !press(4, 14));
#else
    check("refused_key_is_reported", press(4, 11) && call("native_state_take", 0) == 4 &&
                                         g_answers.size() == 1 && g_answers[0].ticket == 11 &&
                                         !g_answers[0].handled);
    check("taken_key_is_reported", press(24, 12) && call("native_state_take", 1) == 24 &&
                                       g_answers.size() == 2 && g_answers[1].ticket == 12 &&
                                       g_answers[1].handled);
    check("no_ticket_no_answer",
          press(25, 0) && call("native_state_take", 0) == 25 && g_answers.size() == 2);
    // A slot is used again: the ticket of its last event must not come back.
    check("dropped_key_counts_as_taken",
          press(4, 13) && call("native_state_close") == 0 && g_answers.size() == 3 &&
              g_answers[2].ticket == 13 && g_answers[2].handled && !press(4, 14));
#endif
    return fails == 0 ? 0 : 1;
}

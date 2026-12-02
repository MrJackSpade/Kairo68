// Saved states on the host (Kairo68#103): a state saved in one machine, loaded in the same machine
// and in a fresh one (the app after a restart), must bring both back to where it was saved.
//
// Usage: state_relaunch <rom dir> <work dir> <image> <cpu MHz> <memory MB> <frames after the boot>
//                       <frames to compare> <frames the fresh machine runs before its load>
//                       [--no-idle-skip] [--no-synth-worker] [--no-direct-memory]
//
// The first machine boots <image>, runs on, saves a state and runs <frames to compare> more,
// recording each frame's picture. Then it loads the state and runs as many frames again; then a
// fresh machine runs <frames before its load> (its own boot, as the app's restarted game does)
// and loads it too. Each load must draw what the first machine drew after its save, frame for
// frame. Pictures go to <work dir> as PPMs. Exits 1 when a check fails.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <map>
#include <vector>

#include "x68k_machine.h"

using kairo68::Config;
using kairo68::X68kMachine;

namespace {

int fail(const std::string &message) {
    std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    return 1;
}

uint64_t hash(const uint8_t *data, size_t size) {
    uint64_t value = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < size; ++i) value = (value ^ data[i]) * 0x100000001b3ull;
    return value;
}

void write_ppm(const std::string &path, const uint8_t *rgba, uint32_t width, uint32_t height) {
    FILE *out = std::fopen(path.c_str(), "wb");
    if (!out) return;
    std::fprintf(out, "P6\n%u %u\n255\n", width, height);
    for (size_t i = 0; i < size_t(width) * height; ++i) std::fwrite(rgba + i * 4, 1, 3, out);
    std::fclose(out);
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 9)
        return fail("usage: state_relaunch <rom dir> <work dir> <image> <cpu MHz> <memory MB> <frames after the boot> "
                    "<frames to compare> <frames before the fresh load>");
    Config config;
    config.rom_dir = argv[1];
    const std::string work = argv[2];
    config.home = work;
    config.media[kairo68::kFloppy0] = argv[3];
    config.cpu_mhz = std::atoi(argv[4]);
    config.ram_mb = std::atoi(argv[5]);
    config.rtc = "19930101000000";
    const long after_boot = std::atol(argv[6]);
    const long compare = std::atol(argv[7]);
    const long fresh_before = std::atol(argv[8]);
    const std::string state = work + "/slot1.state";
    for (int i = 9; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--no-idle-skip") config.idle_skip = false;
        else if (option == "--no-synth-worker") config.synthesis_worker = false;
        else if (option == "--no-direct-memory") config.direct_memory = false;
        else return fail("unknown option " + option);
    }

    std::string error;
    std::vector<int16_t> audio(4096 * 2);
    auto run = [&](X68kMachine &machine, long frames, std::vector<uint64_t> *hashes, const std::string &shot) -> bool {
        for (long i = 0; i < frames; ++i) {
            if (!machine.run_frame(error)) return false;
            while (machine.read_audio(audio.data(), 4096)) {}
            uint32_t width = 0, height = 0;
            const uint8_t *rgba = machine.frame(width, height);
            if (hashes) hashes->push_back(rgba ? hash(rgba, size_t(width) * height * 4) : 0);
            if (!shot.empty() && (i == 0 || i == frames - 1) && rgba)
                write_ppm(work + "/" + shot + "-" + std::to_string(i + 1) + ".ppm", rgba, width, height);
        }
        return true;
    };

    std::vector<uint64_t> original, same, fresh;
    // Each machine's state entries right after its load and one frame later, to name what differs.
    using Entries = std::vector<std::pair<std::string, std::vector<uint8_t>>>;
    Entries same_loaded, same_frame, fresh_loaded, fresh_frame;
    // The same machine's entries, hashed, after each later frame.
    std::vector<std::vector<std::pair<std::string, uint64_t>>> same_entries;
    {
        auto machine = X68kMachine::create(config, error);
        if (!machine) return fail("create: " + error);
        long boot = 0;
        while (machine->booting()) {
            if (!machine->run_frame(error)) return fail("boot: " + error);
            while (machine->read_audio(audio.data(), 4096)) {}
            if (++boot > 60 * 120) return fail("the boot did not end");
        }
        std::printf("boot %ld frames\n", boot);
        if (!run(*machine, after_boot, nullptr, "")) return fail("run: " + error);
        if (!machine->save_state(state, error)) return fail("save: " + error);
        if (!run(*machine, compare, &original, "original")) return fail("after the save: " + error);
        if (!machine->load_state(state, error)) return fail("load in the same machine: " + error);
        same_loaded = machine->state_entries();
        if (!run(*machine, 1, &same, "")) return fail("after the load: " + error);
        same_frame = machine->state_entries();
        for (long i = 1; i < compare; ++i) {
            if (!run(*machine, 1, &same, i == compare - 1 ? "same" : "")) return fail("after the load: " + error);
            std::vector<std::pair<std::string, uint64_t>> entries;
            for (const auto &[name, bytes] : machine->state_entries()) entries.emplace_back(name, hash(bytes.data(), bytes.size()));
            same_entries.push_back(std::move(entries));
        }
    }
    {
        auto machine = X68kMachine::create(config, error);
        if (!machine) return fail("create the fresh machine: " + error);
        if (!run(*machine, fresh_before, nullptr, "")) return fail("fresh run: " + error);
        std::printf("the fresh machine %s booting when it loads\n", machine->booting() ? "is still" : "is no longer");
        if (!machine->load_state(state, error)) return fail("load in the fresh machine: " + error);
        fresh_loaded = machine->state_entries();
        if (!run(*machine, 1, &fresh, "")) return fail("after the fresh load: " + error);
        fresh_frame = machine->state_entries();
        bool reported = false;
        for (long i = 1; i < compare; ++i) {
            if (!run(*machine, 1, &fresh, i == compare - 1 ? "fresh" : "")) return fail("after the fresh load: " + error);
            if (reported) continue;
            const auto &theirs = same_entries[size_t(i - 1)];
            size_t at = 0;
            for (const auto &[name, bytes] : machine->state_entries()) {
                if (at < theirs.size() && theirs[at].first == name && theirs[at].second != hash(bytes.data(), bytes.size())) {
                    std::printf("frame %ld after the loads: %s differs\n", i + 1, name.c_str());
                    reported = true;
                }
                ++at;
            }
        }
    }

    auto differ = [](const char *when, const Entries &a, const Entries &b) {
        std::map<std::string, const std::vector<uint8_t> *> theirs;
        for (const auto &[name, bytes] : b) theirs[name] = &bytes;
        for (const auto &[name, bytes] : a) {
            const auto found = theirs.find(name);
            if (found == theirs.end()) std::printf("%s: %s only after the same-machine load\n", when, name.c_str());
            else if (*found->second != bytes) std::printf("%s: %s differs\n", when, name.c_str());
        }
    };
    differ("right after the loads", same_loaded, fresh_loaded);
    differ("one frame after the loads", same_frame, fresh_frame);
    int failures = 0;
    auto check = [&](const char *what, const std::vector<uint64_t> &replay) {
        long first = -1;
        for (size_t i = 0; i < original.size() && first < 0; ++i)
            if (original[i] != replay[i]) first = long(i) + 1;
        if (first < 0) std::printf("PASS %s\n", what);
        else {
            ++failures;
            std::printf("FAIL %s: frame %ld after the load differs first\n", what, first);
        }
    };
    check("a load in the same machine draws what the machine drew after the save", same);
    check("a load in a fresh machine draws what the machine drew after the save", fresh);
    return failures ? 1 : 0;
}

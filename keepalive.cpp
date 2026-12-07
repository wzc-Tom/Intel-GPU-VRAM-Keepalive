// gpu-keepalive - keep a Windows Intel GPU's VRAM resident while it is idle.
//
// THE PROBLEM
//   On Windows the display driver demotes a graphics adapter's resident allocations
//   when nothing has been submitted to it for a while (measured on this machine:
//   an 8 GiB allocation, idle, is fully gone within ~90 s). For a discrete Arc card
//   that drives no display, that means the whole model an inference engine has
//   resident in VRAM is paged out to system RAM and then to the page file. The next
//   request has to copy every weight back, which is exactly the "the model fell out
//   of VRAM after a minute of being idle" symptom.
//
// THE FIX
//   Submit a trivial kernel periodically. A submission is GPU activity, so the
//   driver's idle timer keeps being reset and the allocation stays resident.
//   Measured on the same 8 GiB allocation: 100% retained past 180 s.
//
// BUILD (oneAPI command prompt, or after setvars.bat)
//   icx -fsycl /EHsc -O2 keepalive.cpp -o gpu-keepalive.exe
//
// USE
//   gpu-keepalive.exe --list
//   gpu-keepalive.exe --watch-process xestrata-engine
//   gpu-keepalive.exe --name "Pro B70" --interval-ms 10000

#include <sycl/sycl.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#pragma comment(lib, "advapi32.lib")   // RegOpenKeyEx / RegQueryValueEx
#endif

namespace {

std::atomic<bool> g_stop{false};

extern "C" void on_signal(int) { g_stop.store(true); }

struct Options {
    bool        list_only     = false;
    bool        verbose       = false;
    bool        all_gpus      = false;
    int         index         = 0;
    bool        index_set     = false;
    int         interval_ms   = 30000;
    std::string name_filter;
    std::string watch_process;   // only tick while a process of this name runs
    int         start_delay_s = 0;
};

void usage() {
    std::printf(
        "gpu-keepalive - keep an idle Intel GPU's VRAM resident on Windows\n"
        "\n"
        "  --list                  list the GPUs, marking each discrete or integrated\n"
        "  --name SUBSTR           use the first device whose name contains SUBSTR\n"
        "  --index N               use device N (see --list)\n"
        "  --all-gpus              keep every GPU, including integrated ones\n"
        "  --interval-ms N         submit a keep-alive every N ms (default 30000)\n"
        "  --watch-process NAME    only tick while a process called NAME is running\n"
        "  --start-delay-s N       wait N s before the first keep-alive\n"
        "  --verbose               print one line per keep-alive\n"
        "  --help                  this text\n");
}

bool parse(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need = [&](const char* what) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s needs a value\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--list")               o.list_only = true;
        else if (a == "--verbose")       o.verbose = true;
        else if (a == "--all-gpus")      o.all_gpus = true;
        else if (a == "--help" || a == "-h") { usage(); std::exit(0); }
        else if (a == "--index")         { o.index = std::atoi(need("--index")); o.index_set = true; }
        else if (a == "--interval-ms")   o.interval_ms = std::atoi(need("--interval-ms"));
        else if (a == "--name")          o.name_filter = need("--name");
        else if (a == "--watch-process") o.watch_process = need("--watch-process");
        else if (a == "--start-delay-s") o.start_delay_s = std::atoi(need("--start-delay-s"));
        else { std::fprintf(stderr, "error: unknown option %s\n", a.c_str()); return false; }
    }
    if (o.interval_ms < 250) {
        std::fprintf(stderr, "error: --interval-ms must be >= 250\n");
        return false;
    }
    return true;
}

std::string device_name(const sycl::device& d) {
    try { return d.get_info<sycl::info::device::name>(); } catch (...) { return "<unknown>"; }
}

std::string backend_name(const sycl::device& d) {
    try {
        switch (d.get_backend()) {
            case sycl::backend::opencl: return "opencl";
#ifdef SYCL_EXT_ONEAPI_BACKEND_LEVEL_ZERO
            case sycl::backend::ext_oneapi_level_zero: return "level_zero";
#endif
            default: return "other";
        }
    } catch (...) { return "?"; }
}

// (Whether a card is discrete is decided by is_integrated_gpu() below, from where
// the adapter sits on the PCI bus. A memory-size test cannot do it: on this machine
// an Arc Pro B70 with 32 GiB of real VRAM and an Arc iGPU with none at all report
// 31.2 GiB and 25.3 GiB respectively, against 31.5 GiB of system RAM.)

#ifdef _WIN32
bool process_running(const std::string& name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;   // cannot tell: keep going
    PROCESSENTRY32 pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32First(snap, &pe)) {
        do {
            std::string exe(pe.szExeFile);
            const auto dot = exe.rfind(".exe");
            if (dot != std::string::npos) exe.erase(dot);
            if (exe == name) { found = true; break; }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}
#else
bool process_running(const std::string&) { return true; }
#endif

void sleep_sliced(int ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!g_stop.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// ---------------------------------------------------------------------------
// Discrete-vs-integrated detection.
//
// A memory-size test cannot do this reliably. On this machine an Arc Pro B70
// (32 GiB of real VRAM) and an Arc iGPU (which has no VRAM at all and reports a
// slice of system RAM) both report a large global_mem_size - 31.2 GiB and
// 25.3 GiB respectively, against 31.5 GiB of system RAM. Any ratio rule either
// keeps the iGPU or drops a real card.
//
// What does separate them is where the adapter sits on the PCI bus. The
// integrated GPU is part of the chipset and enumerates on bus 0; a discrete card
// occupies a slot and enumerates higher (bus 30 for the B70 here). Windows
// records this per adapter under
//
//   HKLM\SYSTEM\CurrentControlSet\Enum\PCI\<devid>\<instance>\LocationInformation
//
// as "...(bus,device,function)". The adapter's display name comes from the same
// key's Driver subkey, which lets us join a SYCL device to its registry entry.
//
// The instance id's leading hex digits are NOT the bus (8 and 3 here) - that is
// an enumeration ordinal and would give the wrong answer.
// ---------------------------------------------------------------------------
#ifdef _WIN32

struct WinAdapter {
    std::string name;
    int bus = -1;
};

std::string win_name_from_driver(const std::string& driver_subkey) {
    // driver_subkey is like "{4d36e968-...}\0001"; DriverDesc lives there.
    const std::string path = "SYSTEM\\CurrentControlSet\\Control\\Class\\" + driver_subkey;
    HKEY k = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, path.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    char buf[512] = {};
    DWORD size = sizeof(buf);
    DWORD type = 0;
    std::string out;
    if (RegQueryValueExA(k, "DriverDesc", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &size) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        out.assign(buf, size ? size - 1 : 0);
    }
    RegCloseKey(k);
    return out;
}

// Parses the "(bus,device,function)" tail out of the location string.
int bus_from_location(const std::string& loc) {
    const auto open = loc.rfind('(');
    const auto close = loc.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close <= open) return -1;
    const std::string inner = loc.substr(open + 1, close - open - 1);
    const auto comma = inner.find(',');
    const std::string bus = (comma == std::string::npos) ? inner : inner.substr(0, comma);
    try {
        return std::stoi(bus);
    } catch (...) {
        return -1;
    }
}

std::vector<WinAdapter> windows_adapters() {
    std::vector<WinAdapter> out;
    const char* root = "SYSTEM\\CurrentControlSet\\Enum\\PCI";
    HKEY pci = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, root, 0, KEY_READ, &pci) != ERROR_SUCCESS) return out;

    char devname[512];
    for (DWORD i = 0;; ++i) {
        DWORD len = sizeof(devname);
        if (RegEnumKeyExA(pci, i, devname, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        // Display-class adapters carry VEN_/DEV_ and have a Driver subkey.
        std::string dev(devname, len);

        HKEY devk = nullptr;
        if (RegOpenKeyExA(pci, dev.c_str(), 0, KEY_READ, &devk) != ERROR_SUCCESS) continue;

        char inst[512];
        for (DWORD j = 0;; ++j) {
            DWORD ilen = sizeof(inst);
            if (RegEnumKeyExA(devk, j, inst, &ilen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            std::string instance(inst, ilen);

            HKEY ik = nullptr;
            if (RegOpenKeyExA(devk, instance.c_str(), 0, KEY_READ, &ik) != ERROR_SUCCESS) continue;

            auto read = [&](const char* value) -> std::string {
                char buf[1024] = {};
                DWORD size = sizeof(buf);
                DWORD type = 0;
                std::string got;
                if (RegQueryValueExA(ik, value, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &size) == ERROR_SUCCESS) {
                    got.assign(buf, size ? size - 1 : 0);
                }
                return got;
            };

            const std::string loc = read("LocationInformation");
            const std::string drv = read("Driver");
            if (!loc.empty() && !drv.empty()) {
                WinAdapter a;
                a.bus = bus_from_location(loc);
                a.name = win_name_from_driver(drv);
                if (a.bus >= 0 && !a.name.empty()) out.push_back(a);
            }
            RegCloseKey(ik);
        }
        RegCloseKey(devk);
    }
    RegCloseKey(pci);
    return out;
}

// True when the SYCL device is the chipset GPU (PCI bus 0). Unknown adapters are
// treated as discrete so a card is never dropped by mistake.
bool is_integrated_gpu(const sycl::device& d) {
    const std::string want = device_name(d);
    const auto adapters = windows_adapters();
    for (const auto& a : adapters) {
        if (a.name == want) return a.bus == 0;
    }
    return false;
}

bool detection_available() { return !windows_adapters().empty(); }

#else
bool is_integrated_gpu(const sycl::device&) { return false; }
bool detection_available() { return false; }
#endif

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parse(argc, argv, opt)) { usage(); return 2; }

    std::vector<sycl::device> devs;
    try {
        for (const auto& d : sycl::device::get_devices(sycl::info::device_type::gpu)) {
            devs.push_back(d);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: could not enumerate SYCL GPU devices: %s\n", e.what());
        return 1;
    }

    if (opt.list_only) {
        if (devs.empty()) std::printf("no SYCL GPU devices found\n");
        const bool det = detection_available();
        for (std::size_t i = 0; i < devs.size(); ++i) {
            const bool integrated = is_integrated_gpu(devs[i]);
            std::printf("[%zu] %-45s (%s)%s\n", i, device_name(devs[i]).c_str(),
                        backend_name(devs[i]).c_str(),
                        integrated ? "  [integrated - skipped]" : "  [discrete - will be kept]");
        }
        if (!det) {
            std::printf("\n(The Windows PCI adapter list was not readable, so integrated GPUs "
                        "could not be told apart; every GPU would be kept.)\n");
        }
        return 0;
    }
    if (devs.empty()) { std::fprintf(stderr, "error: no SYCL GPU devices found\n"); return 1; }

    // Pick the devices to keep alive.
    //
    // The default is automatic: keep every discrete GPU, skip the integrated one.
    // --name and --index override that. See is_integrated_gpu() for why the choice
    // cannot be made on memory size.
    std::vector<sycl::device> targets;

    if (!opt.name_filter.empty()) {
        for (const auto& d : devs) {
            if (device_name(d).find(opt.name_filter) != std::string::npos) { targets.push_back(d); break; }
        }
        if (targets.empty()) {
            std::fprintf(stderr, "error: no GPU device name contains \"%s\"\n", opt.name_filter.c_str());
            for (const auto& d : devs) std::fprintf(stderr, "  %s\n", device_name(d).c_str());
            return 1;
        }
    } else if (opt.index_set) {
        if (opt.index < 0 || static_cast<std::size_t>(opt.index) >= devs.size()) {
            std::fprintf(stderr, "error: --index %d out of range (%zu device(s))\n", opt.index, devs.size());
            return 1;
        }
        targets.push_back(devs[static_cast<std::size_t>(opt.index)]);
    } else if (opt.all_gpus) {
        // Keep every GPU, integrated included. One entry per distinct name: the
        // same card shows up once per backend (OpenCL and Level Zero).
        std::set<std::string> seen;
        for (const auto& d : devs) {
            if (!seen.insert(device_name(d)).second) continue;
            targets.push_back(d);
        }
    } else {
        // Default: every discrete GPU, chosen automatically. See is_integrated_gpu().
        // The same physical card appears once per backend (OpenCL and Level Zero),
        // so keep one entry per distinct name - otherwise each card would get two
        // queues submitting the same no-op.
        std::set<std::string> seen;
        for (const auto& d : devs) {
            if (is_integrated_gpu(d)) continue;
            const std::string n = device_name(d);
            if (!seen.insert(n).second) continue;
            targets.push_back(d);
        }
        if (targets.empty()) {
            // Nothing looked discrete: fall back to every GPU rather than doing nothing.
            std::fprintf(stderr, "note: no discrete GPU identified; keeping every GPU alive\n");
            for (const auto& d : devs) {
                const std::string n = device_name(d);
                if (!seen.insert(n).second) continue;
                targets.push_back(d);
            }
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    for (const auto& d : targets) {
        std::printf("gpu-keepalive: %s (%s), every %d ms%s%s\n",
                    device_name(d).c_str(), backend_name(d).c_str(), opt.interval_ms,
                    opt.watch_process.empty() ? "" : ", while ",
                    opt.watch_process.empty() ? "" : (opt.watch_process + " runs").c_str());
    }
    std::fflush(stdout);

    if (opt.start_delay_s > 0) sleep_sliced(opt.start_delay_s * 1000);

    try {
        // One short-lived queue per device; a no-op kernel each interval.
        std::vector<sycl::queue> queues;
        for (const auto& d : targets) {
            queues.emplace_back(d, [](sycl::exception_list el) {
                for (const auto& e : el) {
                    try { std::rethrow_exception(e); }
                    catch (const std::exception& ex) {
                        std::fprintf(stderr, "async SYCL error: %s\n", ex.what());
                    }
                }
            });
        }

        unsigned long long ticks = 0;
        while (!g_stop.load()) {
            // With --watch-process, do nothing at all while the engine is down.
            if (!opt.watch_process.empty() && !process_running(opt.watch_process)) {
                sleep_sliced(1000);
                continue;
            }
            for (auto& q : queues) {
                q.submit([](sycl::handler& h) { h.single_task([]() {}); });
            }
            for (auto& q : queues) q.wait();
            ++ticks;
            if (opt.verbose) {
                std::printf("tick %llu\n", ticks);
                std::fflush(stdout);
            }
            sleep_sliced(opt.interval_ms);
        }
        for (auto& q : queues) { try { q.wait_and_throw(); } catch (...) {} }
        std::printf("gpu-keepalive: stopped after %llu keep-alive(s)\n", ticks);
        std::fflush(stdout);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}

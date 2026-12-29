#include "QnnRuntime.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef __linux__
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace evision::inference::detail {

Ort::Env& sharedEnv()
{
    static Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "evision_inference"};
    return env;
}

bool ensureQnnProvider(const std::string& providerPath)
{
    static std::mutex mutex;
    static std::string registered;
    std::lock_guard<std::mutex> lock(mutex);
    if (!registered.empty()) {
        if (registered != providerPath)
            throw std::runtime_error(
                "npu backend: QNN provider is already registered from "
                + registered + "; one QNN root per process");
        return false;
    }
    sharedEnv().RegisterExecutionProviderLibrary("QNNExecutionProvider",
                                                 providerPath);
    registered = providerPath;
    return true;
}

std::string normalizeQnnEnvironment(const std::string& dir)
{
#ifdef _WIN32
    _putenv_s("ADSP_LIBRARY_PATH", dir.c_str());
#else
    setenv("ADSP_LIBRARY_PATH", dir.c_str(), 1);
#endif
    const char* raw = std::getenv("DSP_LIBRARY_PATH");
    std::string before = (raw && *raw) ? std::string(raw) : std::string();
#ifdef _WIN32
    _putenv_s("DSP_LIBRARY_PATH", "");
#else
    unsetenv("DSP_LIBRARY_PATH");
#endif
    return before;
}

std::vector<Ort::ConstEpDevice> qnnDevices()
{
    std::vector<Ort::ConstEpDevice> devices;
    for (const auto& d : sharedEnv().GetEpDevices()) {
        if (std::string(d.EpName()) == "QNNExecutionProvider")
            devices.push_back(d);
    }
    return devices;
}

GraphPlacement graphPlacement(Ort::Session& session)
{
    GraphPlacement placement;
    for (const auto& sg : session.GetEpGraphAssignmentInfo()) {
        const std::string ep = sg.GetEpName();
        const int n = static_cast<int>(sg.GetNodes().size());
        if (ep.find("QNN") != std::string::npos)
            placement.htpNodes += n;
        else if (ep == "CPUExecutionProvider")
            placement.cpuNodes += n;
    }
    return placement;
}

bool fileExists(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return f.good();
}

int dspLinkProbe()
{
#ifdef __linux__
    // The probe must never outlast the QNN start-up it protects: 12 s is
    // one glink timeout plus slack, --kill-after covers a hung daemon.
    // GNU timeout only takes options BEFORE the duration; with the old
    // order it ran "timeout 12 --kill-after=3 ...", treated the option as
    // the command, exited 127 and every probe silently skipped, so the
    // dead CDSP never produced the reboot hint.
    FILE* pipe = ::popen("timeout --kill-after=3 12 /usr/bin/fastrpc_test "
                         "2>/dev/null", "r");
    if (!pipe)
        return -1;
    std::string out;
    char buf[256];
    while (std::fgets(buf, sizeof buf, pipe))
        out += buf;
    const int status = ::pclose(pipe);
    const int rc = status != -1 && WIFEXITED(status)
                       ? WEXITSTATUS(status)
                       : -1;
    // 127 = no fastrpc_test on this system: skip the gate, QNN will
    // report its own failure. 124 = timeout(1) fired: the DSP is wedged.
    if (rc == 127)
        return -1;
    if (out.find("Sum = 499500") != std::string::npos
        && out.find("[PASS] libcalculator.so") != std::string::npos
        && rc == 0)
        return 1;
    return 0;
#else
    (void)0;
    return -1;
#endif
}

#ifdef __linux__
namespace {

std::string sysfsRoot()
{
    if (const char* raw = std::getenv("EVISION_REMOTEPROC_ROOT"))
        if (*raw)
            return raw;
    return "/sys/class/remoteproc";
}

std::string readOneLine(const std::string& path)
{
    std::ifstream f(path);
    std::string line;
    std::getline(f, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '
                             || line.back() == '\t'))
        line.pop_back();
    return line;
}

// The remoteprocN index is not stable across kernels (remoteproc0 can be
// adsp or cdsp); the `name` attribute is the contract.
bool findRprocByName(const std::string& wanted, std::string* nodePath)
{
    const std::string root = sysfsRoot();
    DIR* dir = ::opendir(root.c_str());
    if (!dir)
        return false;
    bool found = false;
    while (dirent* e = ::readdir(dir)) {
        const std::string entry = e->d_name;
        if (entry.rfind("remoteproc", 0) != 0)
            continue;
        if (entry.find_first_not_of("0123456789", 10) != std::string::npos)
            continue;
        const std::string path = root + "/" + entry;
        if (readOneLine(path + "/name") == wanted) {
            *nodePath = path;
            found = true;
            break;
        }
    }
    ::closedir(dir);
    return found;
}

// `state` is root-only; the board grants passwordless sudo. timeoutSec > 0
// bounds the write so a fault-stuck kernel cannot hang the caller.
bool writeState(const std::string& nodePath, const std::string& value,
                bool withSudo, int timeoutSec)
{
    std::string cmd;
    if (timeoutSec > 0)
        cmd += "timeout " + std::to_string(timeoutSec) + " ";
    if (withSudo)
        cmd += "sudo -n ";
    cmd += "sh -c 'echo " + value + " > " + nodePath + "/state'";
    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (!pipe)
        return false;
    char buf[128];
    while (std::fgets(buf, sizeof buf, pipe)) {
    }
    const int status = ::pclose(pipe);
    return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool waitForState(const std::string& nodePath,
                  const std::vector<std::string>& wanted, int timeoutMs)
{
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(timeoutMs);
    while (true) {
        const std::string state = readOneLine(nodePath + "/state");
        for (const auto& candidate : wanted)
            if (state == candidate)
                return true;
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        ::usleep(50 * 1000);
    }
}

} // namespace
#endif

int recoverDspLink(std::string* note)
{
    auto setNote = [note](const std::string& text) {
        if (note)
            *note = text;
    };
#ifdef __linux__
    std::string nodePath;
    if (!findRprocByName("cdsp", &nodePath)) {
        setNote("no cDSP remoteproc node (name=\"cdsp\") under "
                + sysfsRoot());
        return -1;
    }
    const std::string before = readOneLine(nodePath + "/state");
    if (before == "attached") {
        // Loaded by the bootloader; remoteproc may not cycle it, and a
        // start write is rejected while it is detached.
        setNote("the cDSP is attached (bootloader-owned) and the link is "
                "wedged; remoteproc cannot cycle it - reboot the board");
        return -1;
    }
    const bool withSudo = ::geteuid() != 0;
    if (before == "running") {
        if (!writeState(nodePath, "stop", withSudo, 5)) {
            setNote("the cDSP is wedged and could not be stopped "
                    "(passwordless sudo unavailable?) - reboot the board");
            return -1;
        }
        if (!waitForState(nodePath, {"offline"}, 3000)) {
            setNote("the cDSP did not reach 'offline' after 'stop'"
                    " - reboot the board");
            return -1;
        }
    } else if (before != "offline") {
        setNote("unexpected cDSP state '" + before + "' - reboot the board");
        return -1;
    }
    if (!writeState(nodePath, "start", withSudo, 0)) {
        setNote("writing 'start' to " + nodePath + "/state failed "
                "(passwordless sudo unavailable?)");
        return -1;
    }
    if (!waitForState(nodePath, {"running", "attached"}, 3000)) {
        // Observed signature of a firmware/device-tree mismatch: the
        // kernel accepts the write and then rejects every ELF segment
        // ("bad phdr da ...") without changing the state.
        setNote("the kernel accepted 'start' but the firmware did not load "
                "(dmesg: 'bad phdr' - firmware and device-tree carveout "
                "addresses differ) - reboot the board");
        return 0;
    }
    if (dspLinkProbe() == 1) {
        setNote("the cDSP was " + before
                + " and has been restarted; the fastrpc link is alive");
        return 1;
    }
    setNote("the cDSP restarted but the fastrpc link still times out");
    return 0;
#else
    (void)0;
    setNote("cDSP recovery is Linux-only");
    return -1;
#endif
}

} // namespace evision::inference::detail

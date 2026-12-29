#include "evision/inference/RuntimeDiagnostics.h"

#include <cctype>
#include <cstdlib>
#include <ctime>
#include <fstream>

#ifdef _WIN32
#include <process.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

namespace evision::inference::diag {
namespace {

std::string envValue(const char* name)
{
    const char* value = std::getenv(name);
    return (value && *value) ? std::string(value) : std::string("<unset>");
}

#ifndef _WIN32

std::string readProc(const std::string& path, std::size_t cap)
{
    std::ifstream file(path, std::ios::binary);
    if (!file.good())
        return {};
    std::string text(cap, '\0');
    file.read(text.data(), static_cast<std::streamsize>(cap));
    text.resize(static_cast<std::size_t>(file.gcount()));
    return text;
}

std::string pidString()
{
    return std::to_string(static_cast<long>(getpid()));
}

#endif

std::string& logTagStorage()
{
    static std::string tag;
    return tag;
}

} // namespace

void setLogTag(const std::string& tag)
{
    logTagStorage() = tag;
}

std::string logTag()
{
    return logTagStorage();
}

void appendLaunchLog(const std::string& line)
{
#ifndef _WIN32
    std::ofstream file("/tmp/evision-launch.log", std::ios::app);
    if (!file.good())
        return;
    char stamp[32] = {};
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
    localtime_r(&now, &parts);
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &parts);
    file << stamp << " pid=" << pidString() << ' ' << logTagStorage() << ' '
         << line << '\n';
#else
    (void)line;
#endif
}

std::string environmentSnapshot()
{
    static const char* const names[] = {
        "ADSP_LIBRARY_PATH", "DSP_LIBRARY_PATH", "LD_LIBRARY_PATH",
        "QNN_SDK_ROOT",      "HEXAGON_SDK_ROOT", "DISPLAY",
        "WAYLAND_DISPLAY",   "XDG_RUNTIME_DIR",  "QT_QPA_PLATFORM",
    };
    std::string text;
    for (const char* name : names) {
        if (!text.empty())
            text += ' ';
        text += name;
        text += '=';
        text += envValue(name);
    }
    return text;
}

std::string mappedQnnHostLibrary()
{
#ifdef _WIN32
    return "<posix only>";
#else
    const std::string maps = readProc("/proc/self/maps", 4u << 20);
    std::size_t position = 0;
    while (position < maps.size()) {
        const std::size_t eol = maps.find('\n', position);
        const std::string line =
            maps.substr(position, eol == std::string::npos
                                      ? std::string::npos
                                      : eol - position);
        position = (eol == std::string::npos) ? maps.size() : eol + 1;
        // The skel/stub stay on the DSP; the host maps the bare libQnnHtp.so.
        if (line.find("libQnnHtp") == std::string::npos)
            continue;
        // maps columns: addr perms offset dev inode [pathname]; skip the
        // five fields, keep the whole path so a QAIRT copy is identifiable.
        std::size_t space = line.find(' ');
        for (int field = 1; field < 5 && space != std::string::npos; ++field)
            space = line.find(' ', space + 1);
        if (space == std::string::npos)
            continue;
        const std::size_t begin = line.find_first_not_of(' ', space);
        if (begin == std::string::npos)
            continue;
        std::string path = line.substr(begin);
        const std::size_t deleted = path.find(" (deleted)");
        if (deleted != std::string::npos)
            path.resize(deleted);
        if (path.find("libQnnHtp.so") == std::string::npos)
            continue;
        return path;
    }
    return "<not mapped>";
#endif
}

std::string otherInstances(const std::string& needle)
{
#ifdef _WIN32
    (void)needle;
    return "<posix only>";
#else
    DIR* dir = opendir("/proc");
    if (!dir)
        return "<scan failed>";
    const std::string self = pidString();
    std::string text;
    while (dirent* entry = readdir(dir)) {
        const std::string pid = entry->d_name;
        if (pid.empty() || pid == self
            || !std::isdigit(static_cast<unsigned char>(pid[0])))
            continue;
        const std::string cmd = readProc("/proc/" + pid + "/cmdline", 4096);
        // Match the executable itself (argv[0] basename), not any process
        // whose command line merely mentions the name.
        const std::string argv0 = cmd.substr(0, cmd.find('\0'));
        const std::size_t slash = argv0.rfind('/');
        const std::string base =
            slash == std::string::npos ? argv0 : argv0.substr(slash + 1);
        if (base != needle)
            continue;
        const std::string environ =
            readProc("/proc/" + pid + "/environ", 1u << 20);
        std::string adsp = "<unset>";
        const std::string key = "ADSP_LIBRARY_PATH=";
        std::size_t at = 0;
        while (at < environ.size()) {
            if (environ.compare(at, key.size(), key) == 0) {
                const std::size_t end = environ.find('\0', at);
                adsp = environ.substr(
                    at + key.size(),
                    end == std::string::npos ? std::string::npos
                                             : end - (at + key.size()));
                break;
            }
            const std::size_t next = environ.find('\0', at);
            if (next == std::string::npos)
                break;
            at = next + 1;
        }
        if (!text.empty())
            text += "; ";
        text += "pid=" + pid + " adsp=" + adsp + " (" + argv0 + ")";
    }
    closedir(dir);
    return text.empty() ? std::string("none") : text;
#endif
}

std::string npuFailureContext(const std::string& rawAdspBefore,
                              const std::string& rawDspBefore,
                              const std::string& qnnRoot)
{
    std::string text;
    text += "\n[npu-diag] adsp(before)=";
    text += rawAdspBefore.empty() ? "<unset>" : rawAdspBefore;
    text += " adsp(now)=" + envValue("ADSP_LIBRARY_PATH");
    text += " dsp(before)=";
    text += rawDspBefore.empty() ? "<unset>" : rawDspBefore;
    text += " dsp(now)=" + envValue("DSP_LIBRARY_PATH");
    text += " qnnRoot=" + qnnRoot;
    text += "\n[npu-diag] libQnnHtp(mapped)=" + mappedQnnHostLibrary();
    text += "\n[npu-diag] " + environmentSnapshot();
    text += "\n[npu-diag] other evision_demo: "
            + otherInstances("evision_demo");
    return text;
}

} // namespace evision::inference::diag

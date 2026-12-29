#include "video/V4l2FrameSource.h"

#include "video/BayerConvert.h"

#include <QtGlobal>

#if defined(Q_OS_LINUX)

#include <QDebug>
#include <QDir>
#include <QMap>
#include <QRgb>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <linux/media-bus-format.h>
#include <linux/media.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>

// ------------------------------------------------------------------ #
// Media-graph routing — the same kernel calls the proven reference
// project (QCS6490-Camera-DSP-vs-CPU_Real-Time-Processing/src/route.cpp)
// makes: read the topology, disable stale links, enable the path from
// the sensor to the capture node, set one Bayer format end to end. The
// path is found by walking up from the capture node, so another
// CSI/CSID/VFE pairing still works. Introduced for the first live
// camera image; the architecture stage will replace it with the
// InputManager backends.
// ------------------------------------------------------------------ #
namespace {

struct Graph {
    std::vector<media_v2_entity> entities;
    std::vector<media_v2_interface> interfaces;
    std::vector<media_v2_pad> pads;
    std::vector<media_v2_link> links;
    std::map<std::uint32_t, std::uint32_t> slot;   // pad id -> index in entity
};

std::string nameOf(const media_v2_entity& entity)
{
    return std::string(entity.name);
}

std::string baseName(const std::string& path)
{
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1U);
}

bool loadGraph(int fd, Graph& graph)
{
    media_v2_topology topology{};
    if (::ioctl(fd, MEDIA_IOC_G_TOPOLOGY, &topology) != 0)
        return false;
    graph.entities.resize(topology.num_entities);
    graph.interfaces.resize(topology.num_interfaces);
    graph.pads.resize(topology.num_pads);
    graph.links.resize(topology.num_links);

    topology.ptr_entities = reinterpret_cast<std::uintptr_t>(graph.entities.data());
    topology.ptr_interfaces = reinterpret_cast<std::uintptr_t>(graph.interfaces.data());
    topology.ptr_pads = reinterpret_cast<std::uintptr_t>(graph.pads.data());
    topology.ptr_links = reinterpret_cast<std::uintptr_t>(graph.links.data());
    if (::ioctl(fd, MEDIA_IOC_G_TOPOLOGY, &topology) != 0)
        return false;

    std::map<std::uint32_t, std::uint32_t> counters;
    for (const media_v2_pad& pad : graph.pads)
        graph.slot[pad.id] = counters[pad.entity_id]++;
    return true;
}

const media_v2_entity* findEntity(const Graph& graph, std::uint32_t id)
{
    for (const media_v2_entity& entity : graph.entities)
        if (entity.id == id)
            return &entity;
    return nullptr;
}

const media_v2_entity* findEntity(const Graph& graph, const std::string& name)
{
    for (const media_v2_entity& entity : graph.entities)
        if (name == nameOf(entity))
            return &entity;
    return nullptr;
}

const media_v2_pad* findPad(const Graph& graph, std::uint32_t id)
{
    for (const media_v2_pad& pad : graph.pads)
        if (pad.id == id)
            return &pad;
    return nullptr;
}

std::uint32_t slotOf(const Graph& graph, std::uint32_t padId)
{
    const auto found = graph.slot.find(padId);
    return found == graph.slot.end() ? 0U : found->second;
}

bool isDataLink(const media_v2_link& link)
{
    return (link.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_DATA_LINK;
}

// Every video node and subdev announces its entity name in sysfs; that is
// the only stable way to map an entity to a /dev node.
std::map<std::string, std::string> nodesByName()
{
    std::map<std::string, std::string> out;
    std::error_code error;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator("/sys/class/video4linux", error)) {
        std::ifstream in(entry.path() / "name");
        std::string name;
        if (!std::getline(in, name) || name.empty())
            continue;
        out[name] = "/dev/" + entry.path().filename().string();
    }
    return out;
}

bool setupLink(int fd, const Graph& graph, const media_v2_link& link, bool on)
{
    const media_v2_pad* source = findPad(graph, link.source_id);
    const media_v2_pad* sink = findPad(graph, link.sink_id);
    if (source == nullptr || sink == nullptr)
        return false;
    media_link_desc desc{};
    desc.source.entity = source->entity_id;
    desc.source.index = slotOf(graph, source->id);
    desc.sink.entity = sink->entity_id;
    desc.sink.index = slotOf(graph, sink->id);
    desc.flags = on ? MEDIA_LNK_FL_ENABLED : 0U;
    return ::ioctl(fd, MEDIA_IOC_SETUP_LINK, &desc) == 0;
}

// Leave exactly one path enabled: disable every changeable data link first.
// Immutable links (sensor -> csiphy) are not ours to touch.
void resetLinks(int fd, const Graph& graph)
{
    for (const media_v2_link& link : graph.links) {
        if (!isDataLink(link) || (link.flags & MEDIA_LNK_FL_IMMUTABLE) != 0 ||
            (link.flags & MEDIA_LNK_FL_ENABLED) == 0)
            continue;
        setupLink(fd, graph, link, false);
    }
}

struct Candidate {
    std::vector<const media_v2_entity*> entities;
    std::vector<const media_v2_link*> links;
};

int trailingIndex(const std::string& name)
{
    std::size_t end = name.size();
    while (end > 0U && std::isdigit(static_cast<unsigned char>(name[end - 1U])) != 0)
        --end;
    if (end == name.size())
        return -1;
    return std::stoi(name.substr(end));
}

void collectPaths(const Graph& graph, const media_v2_entity* current,
                  std::vector<const media_v2_entity*>& stack,
                  std::vector<const media_v2_link*>& links,
                  std::vector<Candidate>& out, unsigned depth)
{
    if (depth > 16U)
        return;
    bool descended = false;
    for (const media_v2_link& link : graph.links) {
        if (!isDataLink(link) || slotOf(graph, link.sink_id) != 0U)
            continue;
        const media_v2_pad* sink = findPad(graph, link.sink_id);
        if (sink == nullptr || sink->entity_id != current->id)
            continue;
        const media_v2_pad* source = findPad(graph, link.source_id);
        if (source == nullptr)
            continue;
        const media_v2_entity* upstream = findEntity(graph, source->entity_id);
        if (upstream == nullptr ||
            std::find(stack.begin(), stack.end(), upstream) != stack.end())
            continue;
        descended = true;
        stack.push_back(upstream);
        links.push_back(&link);
        collectPaths(graph, upstream, stack, links, out, depth + 1U);
        links.pop_back();
        stack.pop_back();
    }
    if (!descended)
        out.push_back(Candidate{stack, links});
}

int scorePath(const Graph& graph, const Candidate& candidate)
{
    int score = static_cast<int>(candidate.entities.size());
    for (const media_v2_link* link : candidate.links)
        if ((link->flags & MEDIA_LNK_FL_ENABLED) != 0)
            score += 10;
    // The sensor hangs off its CSIPHY through an immutable link, so a path
    // that ends at an entity with such an input is the one with a camera.
    for (const media_v2_link& link : graph.links) {
        if ((link.flags & MEDIA_LNK_FL_IMMUTABLE) == 0)
            continue;
        const media_v2_pad* sink = findPad(graph, link.sink_id);
        if (sink != nullptr && sink->entity_id == candidate.entities.back()->id)
            score += 50;
    }
    // Which CSID actually carries a given CSIPHY on this board is not the
    // paired number: on the Dragon Q6A the 4-lane sensor sits on csiphy3
    // and its frames arrive through csid0 (verified with
    // v4l2-ctl: csid3 accepts links/formats/STREAMON and delivers 0 frames;
    // csid0 delivers). Prefer the lowest CSID index instead of phy==csid —
    // that heuristic is what the reference project uses for its own board
    // and it silently misroutes here, leaving the demo at NO SIGNAL.
    int csid = -1;
    int phy = -1;
    for (const media_v2_entity* entity : candidate.entities) {
        const std::string name = nameOf(*entity);
        if (name.rfind("msm_csiphy", 0U) == 0U)
            phy = trailingIndex(name);
        else if (name.rfind("msm_csid", 0U) == 0U)
            csid = trailingIndex(name);
    }
    (void)phy;
    if (csid >= 0)
        score += 100 - csid;
    return score;
}

Candidate bestPath(const Graph& graph, const media_v2_entity* start)
{
    std::vector<Candidate> paths;
    std::vector<const media_v2_entity*> stack{start};
    std::vector<const media_v2_link*> links;
    collectPaths(graph, start, stack, links, paths, 0U);
    Candidate best;
    int bestScore = -1;
    for (const Candidate& candidate : paths) {
        const int score = scorePath(graph, candidate);
        if (score > bestScore) {
            bestScore = score;
            best = candidate;
        }
    }
    return best;   // capture node first, sensor last
}

bool enablePath(int fd, const Graph& graph, const Candidate& candidate)
{
    bool ok = true;
    for (const media_v2_link* link : candidate.links) {
        if ((link->flags & MEDIA_LNK_FL_IMMUTABLE) != 0)
            continue;
        if (!setupLink(fd, graph, *link, true))
            ok = false;
    }
    return ok;
}

std::uint32_t padCount(const Graph& graph, std::uint32_t entityId)
{
    std::uint32_t count = 0U;
    for (const media_v2_pad& pad : graph.pads)
        if (pad.entity_id == entityId)
            ++count;
    return count;
}

bool setPadFormat(const std::string& node, std::uint32_t pad,
                  std::uint32_t width, std::uint32_t height,
                  std::uint32_t code)
{
    if (node.empty())
        return false;
    const int fd = ::open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return false;
    v4l2_subdev_format format{};
    format.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    format.pad = pad;
    format.format.width = width;
    format.format.height = height;
    format.format.code = code;
    format.format.field = V4L2_FIELD_NONE;
    format.format.colorspace = V4L2_COLORSPACE_SRGB;
    const bool ok = ::ioctl(fd, VIDIOC_SUBDEV_S_FMT, &format) == 0;
    ::close(fd);
    return ok;
}

// ------------------------------------------------------------------ #
// Bayer bit-depth table. The sensor's pad is the only truthful source of
// the depth: the VFE advertises 8/10/12/14 on the Q6A, but the imx219 pad
// says SRGGB10_1X10 and 12/14 end in STREAMON EPIPE (EF-01, EF-06).
// ------------------------------------------------------------------ #
// MIPI packed-pixel fourccs used by qcom-camss (videodev2.h shadows some
// of these names across kernel versions, so spell them out locally).
constexpr std::uint32_t kPixRggb12P = v4l2_fourcc('p', 'R', 'C', 'C');
constexpr std::uint32_t kPixRggb14P = v4l2_fourcc('p', 'R', 'E', 'E');
constexpr std::uint32_t kPixRggb16 = v4l2_fourcc('R', 'G', '1', '6');

std::uint32_t mbusCodeForBits(int bits)
{
    switch (bits) {
    case 8:
        return MEDIA_BUS_FMT_SRGGB8_1X8;
    case 10:
        return MEDIA_BUS_FMT_SRGGB10_1X10;
    case 12:
        return MEDIA_BUS_FMT_SRGGB12_1X12;
    case 14:
        return MEDIA_BUS_FMT_SRGGB14_1X14;
    case 16:
        return MEDIA_BUS_FMT_SRGGB16_1X16;
    default:
        return 0U;
    }
}

int bitsFromMbusCode(std::uint32_t code)
{
    switch (code) {
    case MEDIA_BUS_FMT_SRGGB8_1X8:
        return 8;
    case MEDIA_BUS_FMT_SRGGB10_1X10:
        return 10;
    case MEDIA_BUS_FMT_SRGGB12_1X12:
        return 12;
    case MEDIA_BUS_FMT_SRGGB14_1X14:
        return 14;
    case MEDIA_BUS_FMT_SRGGB16_1X16:
        return 16;
    default:
        return 0;
    }
}

std::uint32_t pixelFormatForBits(int bits)
{
    switch (bits) {
    case 8:
        return V4L2_PIX_FMT_SRGGB8;
    case 10:
        return V4L2_PIX_FMT_SRGGB10P;   // 'pRAA' — the Q6A's working route
    case 12:
        return kPixRggb12P;             // 'pRCC'
    case 14:
        return kPixRggb14P;             // 'pREE'
    case 16:
        return kPixRggb16;              // 'RG16'
    default:
        return 0U;
    }
}

// Read the sensor subdev's ACTIVE pad-0 format and report its depth.
int sensorPadBits(const std::string& node)
{
    if (node.empty())
        return 0;
    const int fd = ::open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return 0;
    v4l2_subdev_format format{};
    format.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    format.pad = 0;
    const bool ok = ::ioctl(fd, VIDIOC_SUBDEV_G_FMT, &format) == 0;
    ::close(fd);
    return ok ? bitsFromMbusCode(format.format.code) : 0;
}

// Route the sensor to `video` and set `width x height` Bayer end to end.
// `bits` is in/out: 0 asks for the sensor's maximum depth, which is read
// from its pad and written back (the caller persists the negotiated one).
bool routeCamera(const std::string& media, const std::string& video,
                 std::uint32_t width, std::uint32_t height, int& bits,
                 std::string& error)
{
    const int fd = ::open(media.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        error = "cannot open " + media + ": " + std::strerror(errno);
        return false;
    }

    Graph graph;
    if (!loadGraph(fd, graph) || graph.entities.empty()) {
        ::close(fd);
        error = "cannot read the topology of " + media;
        return false;
    }

    std::string wanted;
    {
        std::ifstream in("/sys/class/video4linux/" + baseName(video) + "/name");
        std::getline(in, wanted);
    }
    const media_v2_entity* capture = findEntity(graph, wanted);
    if (capture == nullptr) {
        ::close(fd);
        error = "no entity for " + video + " (" + wanted + ")";
        return false;
    }

    const Candidate path = bestPath(graph, capture);
    if (path.entities.size() < 2U) {
        ::close(fd);
        error = "no upstream path from " + nameOf(*capture);
        return false;
    }

    const std::map<std::string, std::string> nodes = nodesByName();
    // AUTO depth: the sensor's pad is the truth (imx219 -> 10). An
    // unreadable pad falls back to 10 — the only packing that streams on
    // the Q6A; 8/12/14 are offered by the VFE but deliver nothing (EF-06).
    if (bits <= 0) {
        const auto sensor = nodes.find(nameOf(*path.entities.back()));
        if (sensor != nodes.end())
            bits = sensorPadBits(sensor->second);
        if (bits <= 0)
            bits = 10;
    }
    const std::uint32_t code = mbusCodeForBits(bits);
    if (code == 0U) {
        ::close(fd);
        error = "unsupported Bayer depth " + std::to_string(bits);
        return false;
    }

    resetLinks(fd, graph);
    const bool linked = enablePath(fd, graph, path);

    bool formatted = true;
    std::string refused;
    for (const media_v2_entity* entity : path.entities) {
        if (entity->id == capture->id)
            continue;
        const auto node = nodes.find(nameOf(*entity));
        if (node == nodes.end()) {
            formatted = false;
            refused += nameOf(*entity) + ":no-node ";
            continue;
        }
        const std::uint32_t pads = padCount(graph, entity->id);
        for (std::uint32_t pad = 0; pad < pads && pad < 2U; ++pad) {
            if (!setPadFormat(node->second, pad, width, height, code)) {
                formatted = false;
                refused += nameOf(*entity) + ":" + std::to_string(pad) + " ";
            }
        }
    }
    ::close(fd);

    if (!linked) {
        // A path that ends at an msm_* block never reached a sensor: the
        // camss hardware is healthy and the camera is simply not plugged
        // in. Say so instead of the driver's opaque refusal (the Input
        // Source panel repeats this as "hardware OK - camera not
        // connected").
        const std::string top = nameOf(*path.entities.back());
        error = top.rfind("msm_", 0U) == 0U
                    ? "hardware OK, no sensor on " + top
                          + " (camera not connected)"
                    : "media links refused";
    } else if (!formatted)
        error = "pad formats refused: " + refused;
    return linked && formatted;
}

// ------------------------------------------------------------------ #
// Raw Bayer -> RGB32, the reference CPU engine's arithmetic (black
// pedestal, per-frame AGC shift, bilinear RGGB demosaic, fixed white
// balance, libcamera's 2.2 tone curve) with an AArch64 NEON fast path.
//
// HONEST DEPTH: the sensor's
// FULL code travels through unpack, demosaic and white balance in 16-bit
// lanes (RAW10's 2 low bits kept); only the final tone-curve step is
// 8 bit — exactly what the screen and the models consume. The frame
// therefore leaves as RGB32, and neither FrameBusBridge nor VideoView
// convert it again. The engine lives in video/BayerConvert.h (Qt-free,
// unit-tested against a scalar reference).
// ------------------------------------------------------------------ #
constexpr unsigned kBlack = 16U;
constexpr unsigned kRedGain = 319U;
constexpr unsigned kBlueGain = 556U;
constexpr std::uint32_t kAeLow = 100U;
constexpr std::uint32_t kAeHigh = 140U;
constexpr std::uint32_t kAePeriod = 3U;
constexpr std::uint32_t kAeMaxShift = 6U;

const std::uint8_t kGamma22[256] = {
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   12,  18,  22,  26,  30,  33,  36,  39,  42,  45,  47,  49,  52,
    54,  56,  58,  60,  62,  64,  66,  68,  70,  72,  74,  76,  77,  79,  81,
    82,  84,  85,  87,  89,  90,  92,  93,  95,  96,  98,  99,  100, 102, 103,
    105, 106, 107, 109, 110, 111, 113, 114, 115, 116, 118, 119, 120, 121, 123,
    124, 125, 126, 127, 129, 130, 131, 132, 133, 134, 136, 137, 138, 139, 140,
    141, 142, 143, 144, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156,
    157, 158, 159, 160, 161, 162, 163, 164, 165, 166, 167, 168, 169, 170, 171,
    172, 173, 174, 175, 176, 176, 177, 178, 179, 180, 181, 182, 183, 184, 185,
    186, 187, 187, 188, 189, 190, 191, 192, 193, 193, 194, 195, 196, 197, 198,
    198, 199, 200, 201, 202, 202, 203, 204, 205, 205, 206, 207, 208, 208, 209,
    210, 211, 211, 212, 213, 213, 214, 215, 215, 216, 217, 217, 218, 219, 219,
    220, 221, 221, 222, 223, 223, 224, 224, 225, 226, 226, 227, 228, 228, 229,
    229, 230, 230, 231, 232, 232, 233, 233, 234, 234, 235, 235, 236, 236, 237,
    237, 238, 239, 239, 240, 240, 241, 241, 241, 242, 242, 243, 243, 244, 244,
    245, 245, 246, 246, 246, 247, 247, 248, 248, 249, 249, 249, 250, 250, 250,
    251, 251, 251, 252, 252, 252, 253, 253, 253, 254, 254, 254, 254, 255, 255,
    255,
};

// The reference curve as a 16-bit lookup table over the RAW code range
// (0..maxValue). The 8-bit curve is interpolated with two more bits, so a
// 10-bit code lands BETWEEN two 8-bit curve points and the output keeps
// all four sub-steps per 8-bit level.
void buildGammaLut(int bits, std::vector<std::uint16_t>& lut)
{
    const unsigned maxValue = bits >= 16 ? 65535U : ((1U << bits) - 1U);
    lut.resize(maxValue + 1U);
    for (unsigned v = 0; v <= maxValue; ++v) {
        const unsigned scaled = v * 255U * 4U;   // fits unsigned for 16 bits
        const unsigned sub = scaled / maxValue;  // 0 .. 1020
        unsigned hi = sub >> 2;
        const unsigned frac = sub & 3U;
        if (hi > 255U)
            hi = 255U;
        const unsigned base = kGamma22[hi];
        const unsigned next = kGamma22[hi < 255U ? hi + 1U : 255U];
        const unsigned out = base * 257U
            + (next - base) * 257U * frac / 4U;   // 255*257 = 65535
        lut[v] = static_cast<std::uint16_t>(out > 65535U ? 65535U : out);
    }
}

// Per-depth 8-bit anchors derived once from the 16-bit curve: `display`
// is the exact rounded 16->8 value Qt's RGB64->RGB32 conversion produced,
// `agc` the floored value the auto-gain walk averaged before.
void buildToneAnchors(const std::vector<std::uint16_t>& lut,
                      std::vector<std::uint8_t>& display,
                      std::vector<std::uint8_t>& agc)
{
    display.resize(lut.size());
    agc.resize(lut.size());
    for (std::size_t i = 0; i < lut.size(); ++i) {
        display[i] = static_cast<std::uint8_t>((unsigned(lut[i]) + 128U) / 257U);
        agc[i] = static_cast<std::uint8_t>(lut[i] >> 8);
    }
}

void unpackRow8(const std::uint8_t* src, std::uint16_t* dst, int width,
                unsigned black, unsigned shift, unsigned maxValue)
{
    for (int x = 0; x < width; ++x)
        evision::bayer::storeSample(dst, x, src[x], black, shift, maxValue);
}

// unpackRow10 (MIPI RAW10) lives in video/BayerConvert.h with its NEON
// path; the other depths stay scalar until a sensor needs them.

// 2 pixels in 3 bytes: bytes 3k / 3k+1 are the top 8 bits of pixels 2k and
// 2k+1, byte 3k+2 holds the low 4 bits (high nibble = first pixel). Not
// verified on this board: no 12-bit sensor yet (OQ-01).
void unpackRow12(const std::uint8_t* src, std::uint16_t* dst, int width,
                 unsigned black, unsigned shift, unsigned maxValue)
{
    for (int x = 0; x < width; ++x) {
        const std::size_t base = static_cast<std::size_t>(x / 2) * 3U;
        const unsigned hi = src[base + static_cast<std::size_t>(x & 1)];
        const unsigned lo = (x & 1) ? (src[base + 2U] & 0x0FU)
                                    : (src[base + 2U] >> 4);
        evision::bayer::storeSample(dst, x, (hi << 4) | lo, black, shift, maxValue);
    }
}

// 4 pixels in 7 bytes: bytes 7k..7k+3 are the top 8 bits of pixels
// 4k..4k+3; bytes 7k+4/7k+5 carry the low 2 bits, two pixels per byte.
// Not verified on this board (OQ-01).
void unpackRow14(const std::uint8_t* src, std::uint16_t* dst, int width,
                 unsigned black, unsigned shift, unsigned maxValue)
{
    for (int x = 0; x < width; ++x) {
        const unsigned inGroup = static_cast<unsigned>(x) & 3U;
        const std::size_t base = static_cast<std::size_t>(x / 4) * 7U;
        const unsigned hi = src[base + inGroup];
        const unsigned lo = (src[base + 4U + (inGroup >> 1)] >> (2U * (inGroup & 1U)))
                            & 3U;
        evision::bayer::storeSample(dst, x, (hi << 2) | lo, black, shift, maxValue);
    }
}

// 16-bit Bayer is little-endian per pixel — all 16 bits are the code.
// Not verified on this board (OQ-01).
void unpackRow16(const std::uint8_t* src, std::uint16_t* dst, int width,
                 unsigned black, unsigned shift, unsigned maxValue)
{
    for (int x = 0; x < width; ++x) {
        const unsigned value = static_cast<unsigned>(src[static_cast<std::size_t>(x) * 2U])
            | (static_cast<unsigned>(src[static_cast<std::size_t>(x) * 2U + 1U]) << 8);
        evision::bayer::storeSample(dst, x, value, black, shift, maxValue);
    }
}

// The demosaic, white balance and tone curve live in video/BayerConvert.h
// (scalar reference + NEON row path).

// Auto-gain walk, identical to the reference (two stops a period until the
// green average enters the 100..140 band). It scales the 8-bit samples, not
// the sensor: exposure/gain controls are left untouched.
struct Agc {
    std::uint32_t shift = 0U;
    std::uint32_t ema = 0U;
    std::uint32_t ticks = 0U;

    void update(std::uint32_t luma)
    {
        if (luma == 0U) {
            ema = 0U;
            if (++ticks < kAePeriod)
                return;
            ticks = 0;
            shift = shift + 2U > kAeMaxShift ? kAeMaxShift : shift + 2U;
            return;
        }
        ema = ema == 0U ? luma : (ema * 3U + luma) >> 2;
        if (++ticks < kAePeriod)
            return;
        ticks = 0;
        while (shift < kAeMaxShift && ema < kAeLow) {
            ++shift;
            ema = (ema * 137U) / 100U;
        }
        while (shift > 0U && ema > kAeHigh) {
            --shift;
            ema = (ema * 100U) / 137U;
        }
    }
};

// ------------------------------------------------------------------ #
// UVC side: packed 4:2:2 (YUYV/UYVY) and MJPEG, BT.601 full range.
// ------------------------------------------------------------------ #
inline QRgb yuvToRgb(int y, int u, int v)
{
    const int uc = u - 128;
    const int vc = v - 128;
    const int r = y + ((359 * vc) >> 8);
    const int g = y - ((88 * uc + 183 * vc) >> 8);
    const int b = y + ((454 * uc) >> 8);
    return qRgb(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255));
}

QImage convertPacked422(const std::uint8_t* src, std::uint32_t width,
                        std::uint32_t height, std::uint32_t stride, bool uyvy)
{
    QImage image(static_cast<int>(width), static_cast<int>(height),
                 QImage::Format_RGB32);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t* row = src + static_cast<std::size_t>(y) * stride;
        QRgb* out = reinterpret_cast<QRgb*>(image.scanLine(static_cast<int>(y)));
        std::uint32_t x = 0;
        for (; x + 1 < width; x += 2) {
            const std::uint8_t* p = row + static_cast<std::size_t>(x) * 2U;
            int y0 = 0;
            int y1 = 0;
            int u = 0;
            int v = 0;
            if (uyvy) {
                u = p[0];
                y0 = p[1];
                v = p[2];
                y1 = p[3];
            } else {
                y0 = p[0];
                u = p[1];
                y1 = p[2];
                v = p[3];
            }
            out[x] = yuvToRgb(y0, u, v);
            out[x + 1] = yuvToRgb(y1, u, v);
        }
        if (x < width) {
            // Odd width: the last luma shares the previous chroma pair.
            const std::uint8_t* p = row + static_cast<std::size_t>(x) * 2U;
            out[x] = yuvToRgb(p[0], p[1], p[3]);
        }
    }
    return image;
}

QImage convertMjpeg(const std::uint8_t* src, std::size_t bytes)
{
    const QImage decoded = QImage::fromData(src, static_cast<int>(bytes), "JPG");
    if (decoded.isNull())
        return QImage();
    return decoded.convertToFormat(QImage::Format_RGB32);
}

QString fourccName(std::uint32_t fourcc)
{
    char text[5] = {char(fourcc & 0xff), char((fourcc >> 8) & 0xff),
                    char((fourcc >> 16) & 0xff), char((fourcc >> 24) & 0xff), '\0'};
    return QString::fromLatin1(text);
}

// UVC control plane on the streaming fd. Extended-control ioctls work
// for integer, boolean and menu controls alike (plain G_CTRL does not
// read menu items on every driver).
bool getExtCtrl(int fd, std::uint32_t id, std::int32_t& value)
{
    v4l2_ext_control control{};
    control.id = id;
    v4l2_ext_controls controls{};
    controls.which = 0U;   // V4L2_CTRL_WHICH_CUR_VAL (current values)
    controls.count = 1;
    controls.controls = &control;
    if (::ioctl(fd, VIDIOC_G_EXT_CTRLS, &controls) < 0)
        return false;
    value = control.value;
    return true;
}

bool storeExtCtrl(int fd, std::uint32_t id, std::int32_t value)
{
    v4l2_ext_control control{};
    control.id = id;
    control.value = value;
    v4l2_ext_controls controls{};
    controls.which = 0U;   // V4L2_CTRL_WHICH_CUR_VAL (current values)
    controls.count = 1;
    controls.controls = &control;
    return ::ioctl(fd, VIDIOC_S_EXT_CTRLS, &controls) == 0;
}

} // namespace

namespace evision {

// V4L2 handles of one open session (cpp-only: the header stays portable).
struct V4l2FrameSource::Impl {
    struct Buffer {
        void* data = nullptr;
        std::size_t length = 0;
    };

    int fd = -1;
    bool mplane = false;              // Csi2 = multi-planar, Usb = single
    std::uint32_t pixelFormat = 0U;   // negotiated V4L2 fourcc
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    int bits = 0;                     // negotiated Bayer depth (Csi2)
    bool benchFirst = false;          // EVISION_BENCH: first frame logged
    bool streaming = false;
    std::vector<Buffer> buffers;
    std::vector<std::uint16_t> lanes; // Bayer unpack scratch, full depth (Csi2)
    std::vector<std::uint16_t> gamma; // tone curve for the current depth
    std::vector<std::uint8_t> display; // 16->8 display anchors (RGB32 out)
    std::vector<std::uint8_t> agcLut;  // 8-bit AGC anchors
    int gammaBits = -1;
    Agc agc;
};

V4l2FrameSource::V4l2FrameSource(QObject* parent)
    : FrameSource(parent)
{
}

V4l2FrameSource::V4l2FrameSource(const Config& cfg, QObject* parent)
    : FrameSource(parent)
    , m_config(cfg)
{
    m_mirror.store(cfg.mirror, std::memory_order_relaxed);
}

V4l2FrameSource::~V4l2FrameSource()
{
    close();
}

void V4l2FrameSource::setError(const QString& text)
{
    QMutexLocker lock(&m_mutex);
    m_error = text;
    qWarning("V4l2FrameSource: %s", qPrintable(text));
}

QString V4l2FrameSource::lastError() const
{
    QMutexLocker lock(&m_mutex);
    return m_error;
}

bool V4l2FrameSource::open(const QString& spec)
{
    // "<W>x<H>" (VideoToolbar resolution preset) wins over the config size.
    int wantedW = m_config.width;
    int wantedH = m_config.height;
    const int x = spec.indexOf(QLatin1Char('x'), Qt::CaseInsensitive);
    if (spec.size() >= 7 && x > 3) {
        bool okW = false;
        bool okH = false;
        const int pw = spec.left(x).toInt(&okW);
        const int ph = spec.mid(x + 1).toInt(&okH);
        if (okW && okH && pw >= 160 && ph >= 120) {
            wantedW = pw;
            wantedH = ph;
        }
    }

    if (m_running.load(std::memory_order_acquire)) {
        // A shared source re-opened by another view: only a size change
        // restarts it.
        if (m_impl != nullptr && wantedW == int(m_impl->width) &&
            wantedH == int(m_impl->height))
            return true;
        close();
    } else if (m_impl != nullptr) {
        // The worker stopped on an error; release its handles before retry.
        close();
    }
    m_config.width = wantedW;
    m_config.height = wantedH;

    {
        QMutexLocker lock(&m_mutex);
        m_error.clear();
    }

    // Backend: explicit, or the node's sysfs name ("msm_*" = CSI-2).
    Config::Kind kind = m_config.kind;
    if (kind == Config::Kind::Auto) {
        QString nodeName;
        {
            std::ifstream in("/sys/class/video4linux/" +
                             baseName(m_config.device.toStdString()) + "/name");
            std::string line;
            if (std::getline(in, line))
                nodeName = QString::fromStdString(line);
        }
        kind = nodeName.startsWith(QLatin1String("msm_"))
                   ? Config::Kind::Csi2
                   : (nodeName.isEmpty() ? Config::Kind::Csi2
                                         : Config::Kind::Usb);
    }

    // 1. CSI-2: media graph sensor -> csiphyN -> csidN -> VFE RDI, Bayer
    //    pads. A UVC node has no media graph of ours to route.
    if (kind == Config::Kind::Csi2) {
        // bits 0 = AUTO: routeCamera replaces it with the sensor's pad
        // depth, so the persisted config carries what the hardware gave.
        int bits = m_config.bits;
        std::string routeError;
        if (!routeCamera(m_config.media.toStdString(),
                         m_config.device.toStdString(),
                         static_cast<std::uint32_t>(m_config.width),
                         static_cast<std::uint32_t>(m_config.height), bits,
                         routeError)) {
            setError(QStringLiteral("camera route: %1")
                         .arg(QString::fromStdString(routeError)));
            return false;
        }
        m_config.bits = bits;
    }

    // 2. V4L2 buffers + STREAMON.
    auto* io = new Impl;
    io->mplane = kind == Config::Kind::Csi2;
    io->bits = m_config.bits;
    io->fd = ::open(m_config.device.toLocal8Bit().constData(),
                    O_RDWR | O_CLOEXEC);
    if (io->fd < 0) {
        setError(QStringLiteral("open %1: %2")
                     .arg(m_config.device,
                          QString::fromLocal8Bit(std::strerror(errno))));
        delete io;
        return false;
    }

    auto fail = [&](const char* what) {
        const int error = errno;
        setError(QStringLiteral("%1: %2")
                     .arg(QString::fromLatin1(what),
                          QString::fromLocal8Bit(std::strerror(error))));
        v4l2_buf_type type = io->mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                                        : V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ::ioctl(io->fd, VIDIOC_STREAMOFF, &type);
        for (const Impl::Buffer& buffer : io->buffers)
            if (buffer.data != nullptr)
                ::munmap(buffer.data, buffer.length);
        ::close(io->fd);
        delete io;
        return false;
    };

    v4l2_capability caps{};
    if (::ioctl(io->fd, VIDIOC_QUERYCAP, &caps) < 0)
        return fail("VIDIOC_QUERYCAP");
    const std::uint32_t need = io->mplane ? V4L2_CAP_VIDEO_CAPTURE_MPLANE
                                          : V4L2_CAP_VIDEO_CAPTURE;
    if ((caps.capabilities & need) == 0U ||
        (caps.capabilities & V4L2_CAP_STREAMING) == 0U) {
        errno = EINVAL;
        return fail(io->mplane ? "not a streaming mplane node"
                               : "not a streaming capture node");
    }

    if (io->mplane) {
        v4l2_format format{};
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        format.fmt.pix_mp.width = static_cast<std::uint32_t>(m_config.width);
        format.fmt.pix_mp.height = static_cast<std::uint32_t>(m_config.height);
        const std::uint32_t wanted = pixelFormatForBits(io->bits);
        format.fmt.pix_mp.pixelformat = wanted;
        format.fmt.pix_mp.field = V4L2_FIELD_NONE;
        if (::ioctl(io->fd, VIDIOC_S_FMT, &format) < 0)
            return fail("VIDIOC_S_FMT");
        if (format.fmt.pix_mp.pixelformat != wanted ||
            format.fmt.pix_mp.num_planes != 1U) {
            errno = EINVAL;
            return fail("driver refused the requested Bayer format");
        }
        io->pixelFormat = format.fmt.pix_mp.pixelformat;
        io->width = format.fmt.pix_mp.width;
        io->height = format.fmt.pix_mp.height;
        io->stride = format.fmt.pix_mp.plane_fmt[0].bytesperline;
        if (io->stride == 0U) {
            errno = EINVAL;
            return fail("driver returned a zero stride");
        }
    } else {
        // UVC: prefer YUYV (cheap CPU convert) unless the config asks for
        // MJPEG (lighter bus — the VM's old USB 2.0 controller dropped
        // isochronous packets at YUYV bitrates); UYVY is the fallback.
        std::vector<std::uint32_t> trials;
        switch (m_config.format) {
        case Config::Format::Mjpeg:
            trials = {V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_UYVY};
            break;
        case Config::Format::Yuyv:
            trials = {V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_UYVY};
            break;
        case Config::Format::Auto:
        default:
            trials = {V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_UYVY};
            break;
        }
        bool accepted = false;
        for (const std::uint32_t fourcc : trials) {
            v4l2_format format{};
            format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            format.fmt.pix.width = static_cast<std::uint32_t>(m_config.width);
            format.fmt.pix.height = static_cast<std::uint32_t>(m_config.height);
            format.fmt.pix.pixelformat = fourcc;
            format.fmt.pix.field = V4L2_FIELD_NONE;
            if (::ioctl(io->fd, VIDIOC_S_FMT, &format) < 0)
                continue;
            const std::uint32_t got = format.fmt.pix.pixelformat;
            if (got != V4L2_PIX_FMT_YUYV && got != V4L2_PIX_FMT_UYVY &&
                got != V4L2_PIX_FMT_MJPEG)
                continue;
            io->pixelFormat = got;
            io->width = format.fmt.pix.width;
            io->height = format.fmt.pix.height;
            io->stride = format.fmt.pix.bytesperline != 0U
                             ? format.fmt.pix.bytesperline
                             : 2U * io->width;
            accepted = true;
            break;
        }
        if (!accepted) {
            errno = EINVAL;
            return fail("no supported UVC format (YUYV/MJPEG/UYVY)");
        }
    }

    // Frame-interval request (Usb; mode combos). Many UVC
    // drivers honour it; those that don't keep their own rate — open() must
    // not fail just because S_PARM was ignored.
    if (m_config.fps > 0) {
        v4l2_streamparm parm{};
        parm.type = io->mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                               : V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (::ioctl(io->fd, VIDIOC_G_PARM, &parm) == 0
            && (parm.parm.capture.capability & V4L2_CAP_TIMEPERFRAME) != 0U) {
            parm.parm.capture.timeperframe.numerator = 1;
            parm.parm.capture.timeperframe.denominator =
                static_cast<std::uint32_t>(m_config.fps);
            if (::ioctl(io->fd, VIDIOC_S_PARM, &parm) == 0) {
                v4l2_streamparm check{};
                check.type = parm.type;
                if (::ioctl(io->fd, VIDIOC_G_PARM, &check) == 0
                    && check.parm.capture.timeperframe.numerator != 0U) {
                    const double actual =
                        double(check.parm.capture.timeperframe.denominator)
                        / double(check.parm.capture.timeperframe.numerator);
                    if (actual >= 0.5)
                        m_config.fps = int(actual + 0.5);
                }
            }
        }
    }

    v4l2_buf_type type = io->mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                                    : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    v4l2_requestbuffers request{};
    request.count = static_cast<std::uint32_t>(m_config.buffers);
    request.type = type;
    request.memory = V4L2_MEMORY_MMAP;
    if (::ioctl(io->fd, VIDIOC_REQBUFS, &request) < 0)
        return fail("VIDIOC_REQBUFS");
    if (request.count < 2U) {
        errno = EINVAL;
        return fail("driver granted fewer than two buffers");
    }

    io->buffers.resize(request.count);
    for (std::uint32_t index = 0; index < request.count; ++index) {
        Impl::Buffer& slot = io->buffers[index];
        v4l2_plane planes[VIDEO_MAX_PLANES]{};
        v4l2_buffer buffer{};
        buffer.type = type;
        buffer.memory = V4L2_MEMORY_MMAP;
        buffer.index = index;
        if (io->mplane) {
            buffer.length = 1;
            buffer.m.planes = planes;
        }
        if (::ioctl(io->fd, VIDIOC_QUERYBUF, &buffer) < 0)
            return fail("VIDIOC_QUERYBUF");

        const std::size_t length =
            io->mplane ? static_cast<std::size_t>(planes[0].length)
                       : static_cast<std::size_t>(buffer.length);
        const off_t offset =
            io->mplane ? static_cast<off_t>(planes[0].m.mem_offset)
                       : static_cast<off_t>(buffer.m.offset);
        slot.length = length;
        slot.data = ::mmap(nullptr, length, PROT_READ | PROT_WRITE,
                           MAP_SHARED, io->fd, offset);
        if (slot.data == MAP_FAILED) {
            slot.data = nullptr;
            return fail("mmap capture buffer");
        }
        if (::ioctl(io->fd, VIDIOC_QBUF, &buffer) < 0)
            return fail("VIDIOC_QBUF");
    }

    if (::ioctl(io->fd, VIDIOC_STREAMON, &type) < 0)
        return fail("VIDIOC_STREAMON");
    io->streaming = true;

    m_impl = io;
    // S_FMT may have negotiated a different size than requested (UVC
    // snaps to a supported mode): keep config() truthful, the toolbar
    // and the settings panel read it to show the real capture size.
    m_config.width = int(io->width);
    m_config.height = int(io->height);
    m_size = QSize(int(io->width), int(io->height));
    {
        QMutexLocker lock(&m_mutex);
        m_latest = Frame{};
    }
    m_stop.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    startWorker();
    qInfo("V4l2FrameSource: %s %ux%u %s (%s)", qPrintable(m_config.device),
          io->width, io->height,
          qPrintable(fourccName(io->pixelFormat)),
          io->mplane ? "CSI-2 mplane" : "UVC single-plane");
    // EVISION_BENCH: the 8-vs-10-bit matrix reads the NEGOTIATED reality
    // from a shell — qInfo above only reaches the in-app Log window.
    if (qEnvironmentVariableIsSet("EVISION_BENCH"))
        std::fprintf(stderr,
                     "[BENCH] opened %s %ux%u fmt=%s stride=%u bits=%d\n",
                     qPrintable(m_config.device), io->width, io->height,
                     qPrintable(fourccName(io->pixelFormat)), io->stride,
                     io->bits);
    return true;
}

void V4l2FrameSource::close()
{
    m_stop.store(true, std::memory_order_release);
    if (m_thread.joinable())
        m_thread.join();
    m_running.store(false, std::memory_order_release);

    if (m_impl != nullptr) {
        if (m_impl->streaming) {
            v4l2_buf_type type = m_impl->mplane
                                     ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                                     : V4L2_BUF_TYPE_VIDEO_CAPTURE;
            ::ioctl(m_impl->fd, VIDIOC_STREAMOFF, &type);
        }
        for (const Impl::Buffer& buffer : m_impl->buffers)
            if (buffer.data != nullptr)
                ::munmap(buffer.data, buffer.length);
        ::close(m_impl->fd);
        delete m_impl;
        m_impl = nullptr;
    }

    QMutexLocker lock(&m_mutex);
    m_latest = Frame{};
}

void V4l2FrameSource::startWorker()
{
    m_thread = std::thread(&V4l2FrameSource::threadLoop, this);
}

Frame V4l2FrameSource::grabFrame()
{
    QMutexLocker lock(&m_mutex);
    if (!m_latest.valid)
        return Frame{};
    Frame frame = m_latest;
    frame.grabMs = monoMsNow();
    frame.deliveredMs = frame.grabMs;
    return frame;
}

// ------------------------------------------------------------------ #
// Discovery: identity + formats/sizes/rates of a node WITHOUT
// streaming. Kept here (same file, same V4L2 include set) so the GUI
// panel gets one call instead of duplicating ioctl code; the panel
// walks the result, it never opens /dev itself.
// ------------------------------------------------------------------ #

namespace {

int fpsFromInterval(const v4l2_fract& interval)
{
    if (interval.numerator == 0U || interval.denominator == 0U)
        return 0;
    const double fps = double(interval.denominator) / double(interval.numerator);
    return int(fps + 0.5);
}

bool probeFormats(int fd, v4l2_buf_type type, QVector<V4l2FrameSource::FormatInfo>& out)
{
    for (int f = 0; f < 16; ++f) {
        v4l2_fmtdesc desc{};
        desc.index = std::uint32_t(f);
        desc.type = type;
        if (::ioctl(fd, VIDIOC_ENUM_FMT, &desc) < 0)
            break;
        V4l2FrameSource::FormatInfo info;
        info.fourcc = fourccName(desc.pixelformat);
        info.description = QString::fromLatin1(
            reinterpret_cast<const char*>(desc.description));

        // Every advertised size gets its OWN interval list: the Input
        // Source offers format / resolution / rate as three dependent
        // combos, so "1280x720@15" and "640x480@30"
        // must both be selectable modes, not just the largest size.
        auto enumerateRates = [&](std::uint32_t w, std::uint32_t h) {
            const QSize qs{int(w), int(h)};
            for (int i = 0; i < 16; ++i) {
                v4l2_frmivalenum interval{};
                interval.index = std::uint32_t(i);
                interval.pixel_format = desc.pixelformat;
                interval.width = w;
                interval.height = h;
                if (::ioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &interval) < 0)
                    break;
                if (interval.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
                    const int fps = fpsFromInterval(interval.discrete);
                    if (fps <= 0)
                        continue;
                    bool dup = false;
                    for (const V4l2FrameSource::Rate& r : info.rates)
                        if (r.size == qs && r.fps == fps) {
                            dup = true;
                            break;
                        }
                    if (!dup)
                        info.rates.append(V4l2FrameSource::Rate{qs, fps});
                    info.maxFps = qMax(info.maxFps, fps);
                } else {
                    const int fps = fpsFromInterval(interval.stepwise.min);
                    if (fps > 0) {
                        info.rates.append(V4l2FrameSource::Rate{qs, fps});
                        info.maxFps = qMax(info.maxFps, fps);
                    }
                    break;
                }
            }
        };
        for (int s = 0; s < 24; ++s) {
            v4l2_frmsizeenum size{};
            size.index = std::uint32_t(s);
            size.pixel_format = desc.pixelformat;
            if (::ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &size) < 0)
                break;
            if (size.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                info.sizes.append(QSize(int(size.discrete.width),
                                        int(size.discrete.height)));
                enumerateRates(size.discrete.width, size.discrete.height);
            } else {
                info.sizes.append(QSize(int(size.stepwise.min_width),
                                        int(size.stepwise.min_height)));
                info.sizes.append(QSize(int(size.stepwise.max_width),
                                        int(size.stepwise.max_height)));
                enumerateRates(size.stepwise.min_width,
                               size.stepwise.min_height);
                enumerateRates(size.stepwise.max_width,
                               size.stepwise.max_height);
                break;
            }
        }
        out.append(info);
    }
    return !out.isEmpty();
}

// Capture fourcc -> Bayer mbus code on the sensor pad (only the raw
// formats this converter understands). 12/14 paths are implemented but
// unproven on this board (no such sensor yet).
std::uint32_t bayerMbusCode(const QString& fourcc)
{
    const QString upper = fourcc.trimmed().toUpper();
    if (upper == QLatin1String("RGGB") || upper == QLatin1String("SRGGB8"))
        return MEDIA_BUS_FMT_SRGGB8_1X8;
    if (upper == QLatin1String("PRAA") || upper == QLatin1String("SRGGB10P"))
        return MEDIA_BUS_FMT_SRGGB10_1X10;
    if (upper == QLatin1String("PRCC") || upper == QLatin1String("SRGGB12P"))
        return MEDIA_BUS_FMT_SRGGB12_1X12;
    if (upper == QLatin1String("PREE") || upper == QLatin1String("SRGGB14P"))
        return MEDIA_BUS_FMT_SRGGB14_1X14;
    if (upper == QLatin1String("RG16") || upper == QLatin1String("SRGGB16"))
        return MEDIA_BUS_FMT_SRGGB16_1X16;
    return 0;
}

// The capture node advertises a CONTINUOUS span (1x1..8191x8191 on the
// Q6A) and no rates; the camera's real modes live on the sensor subdev
// (imx219: 3280x2464, 1920x1080, 1640x1232, 640x480 — verified
// on the board). Read them so the mode combos offer what the sensor can
// actually stream.
QVector<QSize> subdevFrameSizes(const QString& node, std::uint32_t code)
{
    QVector<QSize> out;
    const int fd = ::open(node.toLocal8Bit().constData(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return out;
    for (int i = 0; i < 32; ++i) {
        v4l2_subdev_frame_size_enum size{};
        size.index = std::uint32_t(i);
        size.pad = 0;
        size.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        size.code = code;
        if (::ioctl(fd, VIDIOC_SUBDEV_ENUM_FRAME_SIZE, &size) < 0)
            break;
        // The subdev enum reports only the supported range; the sensor
        // drivers here list discrete modes as min == max.
        if (size.min_width != size.max_width
            || size.min_height != size.max_height)
            continue;
        const QSize qs{int(size.min_width), int(size.min_height)};
        if (!out.contains(qs))
            out.append(qs);
    }
    ::close(fd);
    return out;
}

} // namespace

bool V4l2FrameSource::probeDevice(const QString& node, DeviceInfo* out,
                                  QString* error)
{
    if (out != nullptr)
        *out = DeviceInfo{};
    if (out == nullptr || node.isEmpty()) {
        if (error != nullptr)
            *error = QStringLiteral("empty device node");
        return false;
    }
    out->node = node;

    const int fd = ::open(node.toLocal8Bit().constData(),
                          O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (error != nullptr)
            *error = QStringLiteral("open %1: %2").arg(
                node, QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    v4l2_capability caps{};
    if (::ioctl(fd, VIDIOC_QUERYCAP, &caps) < 0) {
        if (error != nullptr)
            *error = QStringLiteral("VIDIOC_QUERYCAP %1: %2").arg(
                node, QString::fromLocal8Bit(std::strerror(errno)));
        ::close(fd);
        return false;
    }

    const std::uint32_t deviceCaps =
        (caps.capabilities & V4L2_CAP_DEVICE_CAPS) != 0U
            ? caps.device_caps
            : caps.capabilities;
    out->name = QString::fromUtf8(reinterpret_cast<const char*>(caps.card));
    out->driver = QString::fromLatin1(
        reinterpret_cast<const char*>(caps.driver));
    out->bus = QString::fromLatin1(
        reinterpret_cast<const char*>(caps.bus_info));
    out->version = QStringLiteral("%1.%2.%3")
                       .arg((caps.version >> 16) & 0xffU)
                       .arg((caps.version >> 8) & 0xffU)
                       .arg(caps.version & 0xffU);
    out->capture = (deviceCaps &
                    (V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_VIDEO_CAPTURE_MPLANE)) != 0U;
    out->streaming = (deviceCaps & V4L2_CAP_STREAMING) != 0U;

    if (out->capture) {
        const v4l2_buf_type type =
            (deviceCaps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) != 0U
                ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                : V4L2_BUF_TYPE_VIDEO_CAPTURE;
        probeFormats(fd, type, out->formats);
    }
    ::close(fd);
    return true;
}

QVector<V4l2FrameSource::DeviceInfo> V4l2FrameSource::enumerateDevices(
    QString* error)
{
    QVector<DeviceInfo> result;

    // /dev/videoN sorted by the numeric suffix, not lexically (video10
    // before video9 reads as a bug in the list).
    QList<QPair<int, QString>> nodes;
    const QStringList names = QDir(QStringLiteral("/dev")).entryList(
        {QStringLiteral("video*")}, QDir::System | QDir::Files);
    for (const QString& name : names) {
        const QString suffix = name.mid(5);
        bool ok = false;
        const int index = suffix.toInt(&ok);
        if (ok)
            nodes.append({index, QStringLiteral("/dev/") + name});
    }
    std::sort(nodes.begin(), nodes.end(),
              [](const QPair<int, QString>& a, const QPair<int, QString>& b) {
                  return a.first < b.first;
              });

    QStringList problems;
    for (const auto& node : nodes) {
        DeviceInfo info;
        QString reason;
        if (!probeDevice(node.second, &info, &reason)) {
            problems << reason;
            continue;
        }
        if (!info.capture)
            continue;   // UVC metadata node (/dev/video1 for most webcams)
        result.append(info);
    }

    if (result.isEmpty() && error != nullptr) {
        *error = problems.isEmpty()
                     ? QStringLiteral("no /dev/video* capture nodes")
                     : problems.first();
    }
    return result;
}

QVector<V4l2FrameSource::CsiDevice> V4l2FrameSource::enumerateCsiDevices(
    QString* error)
{
    QVector<CsiDevice> result;

    // Entity name -> /dev node, the same sysfs map routeCamera uses.
    const std::map<std::string, std::string> nodes = nodesByName();

    // /dev/mediaN sorted numerically (media10 after media9).
    QList<QPair<int, QString>> medias;
    const QStringList names = QDir(QStringLiteral("/dev")).entryList(
        {QStringLiteral("media*")}, QDir::System | QDir::Files);
    for (const QString& name : names) {
        bool ok = false;
        const int index = name.mid(5).toInt(&ok);
        if (ok)
            medias.append({index, QStringLiteral("/dev/") + name});
    }
    std::sort(medias.begin(), medias.end(),
              [](const QPair<int, QString>& a, const QPair<int, QString>& b) {
                  return a.first < b.first;
              });

    QStringList problems;
    QStringList seenSensors;   // one entry per physical sensor
    for (const auto& media : medias) {
        const int fd = ::open(media.second.toLocal8Bit().constData(),
                              O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;   // another driver's media device
        Graph graph;
        const bool loaded = loadGraph(fd, graph) && !graph.entities.empty();
        ::close(fd);
        if (!loaded) {
            problems << QStringLiteral("cannot read the topology of %1")
                            .arg(media.second);
            continue;
        }

        // Several VFE RDI nodes may reach one sensor; keep the best path
        // (the same scoring routeCamera uses) per sensor, then list it.
        QMap<QString, QPair<int, CsiDevice>> best;
        for (const media_v2_entity& entity : graph.entities) {
            const auto node = nodes.find(nameOf(entity));
            if (node == nodes.end())
                continue;
            const QString video = QString::fromStdString(node->second);
            if (!video.startsWith(QLatin1String("/dev/video")))
                continue;
            DeviceInfo info;
            QString reason;
            if (!probeDevice(video, &info, &reason) || !info.capture)
                continue;   // metadata / subdev / not a capture node
            const Candidate path = bestPath(graph, &entity);
            if (path.entities.size() < 3U)
                continue;   // no sensor upstream (bare CSIPHY)
            const QString sensor =
                QString::fromStdString(nameOf(*path.entities.back()));
            // A path that ends at an msm_* block has no camera on it.
            if (sensor.isEmpty() || sensor.startsWith(QLatin1String("msm_")))
                continue;
            const int score = scorePath(graph, path);
            const auto known = best.find(sensor);
            if (known != best.end() && known->first >= score)
                continue;
            CsiDevice device;
            device.node = video;
            device.media = media.second;
            device.sensor = sensor;
            device.name = QString::fromStdString(nameOf(entity));
            // Raw Bayer formats only, with the SENSOR's discrete sizes
            // (the capture node's own list is a continuous span).
            const auto subdev = nodes.find(sensor.toStdString());
            for (const FormatInfo& fmt : info.formats) {
                const std::uint32_t code = bayerMbusCode(fmt.fourcc);
                if (code == 0)
                    continue;
                FormatInfo mode = fmt;
                if (subdev != nodes.end()) {
                    // The sensor enumerates the sizes it really supports for
                    // this packing; an empty answer means the VFE lists a
                    // phantom depth (imx219: the VFE advertises 12/14, the
                    // sensor pad says 10 — EF-06). Drop it.
                    const QVector<QSize> sizes = subdevFrameSizes(
                        QString::fromStdString(subdev->second), code);
                    if (sizes.isEmpty())
                        continue;
                    mode.sizes = sizes;
                    mode.rates.clear();
                    mode.maxFps = 0;
                } else if (mode.rates.isEmpty()) {
                    // No sensor subdev: drop the span sentinel (1x1).
                    QVector<QSize> sane;
                    for (const QSize& s : mode.sizes)
                        if (s.width() >= 320 && s.height() >= 240)
                            sane.append(s);
                    mode.sizes = sane;
                }
                device.formats.append(mode);
            }
            best[sensor] = {score, device};
        }
        // key()/value(): a QMap iterator dereferences to the VALUE only on
        // Qt 6.4 (pair semantics are not portable across Qt versions).
        for (auto it = best.cbegin(); it != best.cend(); ++it) {
            if (seenSensors.contains(it.key()))
                continue;
            seenSensors << it.key();
            result.append(it.value().second);
        }
    }

    if (result.isEmpty() && error != nullptr) {
        *error = problems.isEmpty()
                     ? QStringLiteral("no CSI-2 capture node with a sensor")
                     : problems.first();
    }
    return result;
}

V4l2FrameSource::CsiHardwareState V4l2FrameSource::csiHardwareState()
{
    CsiHardwareState state;
#if defined(Q_OS_LINUX)
    // Same /dev/mediaN order as enumerateCsiDevices so both functions
    // talk about the same graph when a board has several.
    QList<QPair<int, QString>> medias;
    const QStringList names = QDir(QStringLiteral("/dev")).entryList(
        {QStringLiteral("media*")}, QDir::System | QDir::Files);
    for (const QString& name : names) {
        bool ok = false;
        const int index = name.mid(5).toInt(&ok);
        if (ok)
            medias.append({index, QStringLiteral("/dev/") + name});
    }
    std::sort(medias.begin(), medias.end(),
              [](const QPair<int, QString>& a, const QPair<int, QString>& b) {
                  return a.first < b.first;
              });

    bool anyCamss = false;
    for (const auto& media : medias) {
        const int fd = ::open(media.second.toLocal8Bit().constData(),
                              O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;   // another driver's media device
        Graph graph;
        const bool loaded = loadGraph(fd, graph) && !graph.entities.empty();
        ::close(fd);
        if (!loaded)
            continue;

        int csiphy = 0, csid = 0, vfe = 0;
        for (const media_v2_entity& entity : graph.entities) {
            const std::string name = nameOf(entity);
            if (name.rfind("msm_csiphy", 0U) == 0U)
                ++csiphy;
            else if (name.rfind("msm_csid", 0U) == 0U)
                ++csid;
            else if (name.rfind("msm_vfe", 0U) == 0U)
                ++vfe;
        }
        if (csiphy == 0 && csid == 0 && vfe == 0)
            continue;   // not a camss graph
        anyCamss = true;
        state.media = media.second;
        state.csiphy += csiphy;
        state.csid += csid;
        state.vfe += vfe;

        // A sensor is the entity linked straight into a CSIPHY pad. That
        // link is immutable and exists only when the camera is present,
        // so it is the physical-connection proof a bare CSIPHY lacks.
        for (const media_v2_link& link : graph.links) {
            if (!isDataLink(link))
                continue;
            const media_v2_pad* sink = findPad(graph, link.sink_id);
            if (sink == nullptr)
                continue;
            const media_v2_entity* down = findEntity(graph, sink->entity_id);
            if (down == nullptr || nameOf(*down).rfind("msm_csiphy", 0U) != 0U)
                continue;
            const media_v2_pad* source = findPad(graph, link.source_id);
            if (source == nullptr)
                continue;
            const media_v2_entity* up = findEntity(graph, source->entity_id);
            if (up == nullptr)
                continue;
            const QString sensor = QString::fromStdString(nameOf(*up));
            if (sensor.isEmpty() || sensor.startsWith(QLatin1String("msm_")))
                continue;
            if (!state.sensors.contains(sensor))
                state.sensors << sensor;
        }
    }

    if (!anyCamss) {
        state.status = CsiHardwareState::Status::HardwareAbsent;
        state.details = QStringLiteral(
            "no CSI-2 hardware (no Qualcomm camss media graph)");
    } else if (state.sensors.isEmpty()) {
        state.status = CsiHardwareState::Status::NoSensor;
        state.details = QStringLiteral(
            "CSI-2 hardware OK (%1 CSIPHY, %2 CSID, %3 VFE); "
            "camera not connected")
            .arg(state.csiphy).arg(state.csid).arg(state.vfe);
    } else {
        state.status = CsiHardwareState::Status::SensorPresent;
        state.details = QStringLiteral("CSI-2 sensor connected: %1")
                            .arg(state.sensors.join(QLatin1String(", ")));
    }
#else
    state.details = QStringLiteral("V4L2 discovery is Linux-only");
#endif
    return state;
}

QVector<V4l2FrameSource::ControlInfo> V4l2FrameSource::controls() const
{
    QVector<ControlInfo> result;
    Impl* io = m_impl;
    if (io == nullptr || io->fd < 0 || io->mplane)
        return result;   // CSI-2 Bayer node has no UVC controls

    v4l2_queryctrl query{};
    query.id = V4L2_CTRL_FLAG_NEXT_CTRL;
    while (::ioctl(io->fd, VIDIOC_QUERYCTRL, &query) == 0) {
        const std::uint32_t id = query.id & ~std::uint32_t(V4L2_CTRL_FLAG_NEXT_CTRL);
        query.id = id | V4L2_CTRL_FLAG_NEXT_CTRL;
        if ((query.flags & V4L2_CTRL_FLAG_DISABLED) != 0U ||
            query.type == V4L2_CTRL_TYPE_CTRL_CLASS)
            continue;

        ControlInfo info;
        info.id = int(id);
        info.name = QString::fromLatin1(
            reinterpret_cast<const char*>(query.name));
        info.type = int(query.type);
        info.minimum = query.minimum;
        info.maximum = query.maximum;
        info.step = query.step > 0 ? query.step : 1;
        info.defaultValue = query.default_value;
        info.flags = int(query.flags);
        info.inactive = (query.flags & V4L2_CTRL_FLAG_INACTIVE) != 0U;
        if (query.type == V4L2_CTRL_TYPE_MENU ||
            query.type == V4L2_CTRL_TYPE_INTEGER_MENU) {
            for (int index = query.minimum; index <= query.maximum; ++index) {
                v4l2_querymenu item{};
                item.id = id;
                item.index = std::uint32_t(index);
                if (::ioctl(io->fd, VIDIOC_QUERYMENU, &item) == 0 && item.name[0])
                    info.menu << QString::fromUtf8(
                        reinterpret_cast<const char*>(item.name));
                else
                    info.menu << QString::number(index);
            }
        }
        std::int32_t value = query.default_value;
        if (!getExtCtrl(io->fd, id, value))
            value = query.default_value;
        info.value = value;
        result.append(info);
    }
    return result;
}

bool V4l2FrameSource::setControl(int id, int value)
{
    Impl* io = m_impl;
    if (io == nullptr || io->fd < 0 || io->mplane)
        return false;
    return storeExtCtrl(io->fd, std::uint32_t(id), std::int32_t(value));
}

QImage V4l2FrameSource::convertFrame(const std::uint8_t* data,
                                     std::size_t bytesUsed)
{
    Impl* io = m_impl;
    if (io == nullptr || data == nullptr)
        return QImage();

    if (!io->mplane) {
        QImage image =
            io->pixelFormat == V4L2_PIX_FMT_MJPEG
                ? convertMjpeg(data, bytesUsed)
                : convertPacked422(data, io->width, io->height, io->stride,
                                   io->pixelFormat == V4L2_PIX_FMT_UYVY);
        // Usb horizontal mirror: some camera modules
        // ship a sensor-native mirrored image. Per-frame flag, so the
        // panel can flip it live without re-opening the stream.
        if (!image.isNull() && m_mirror.load(std::memory_order_relaxed))
            image = image.mirrored(true, false);
        return image;
    }

    const int width = int(io->width);
    const int height = int(io->height);
    if (!io->benchFirst && qEnvironmentVariableIsSet("EVISION_BENCH")) {
        io->benchFirst = true;
        std::fprintf(stderr, "[BENCH] frame %dx%d bits=%d bytesUsed=%zu "
                             "stride=%u\n",
                     width, height, io->bits, bytesUsed, io->stride);
    }
    const std::size_t pixels = static_cast<std::size_t>(width) * height;
    if (io->lanes.size() != pixels)
        io->lanes.resize(pixels);

    // The frame keeps the sensor's OWN depth: 10 bits stay 1024 levels.
    const int bits = io->bits > 0 ? io->bits : 10;
    const unsigned maxValue = bits >= 16 ? 65535U : ((1U << bits) - 1U);
    const unsigned black = kBlack << (bits > 8 ? bits - 8 : 0);
    if (io->gammaBits != bits) {
        buildGammaLut(bits, io->gamma);
        buildToneAnchors(io->gamma, io->display, io->agcLut);
        io->gammaBits = bits;
    }

    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row =
            data + static_cast<std::size_t>(y) * io->stride;
        std::uint16_t* dst =
            io->lanes.data() + static_cast<std::size_t>(y) * width;
        switch (bits) {
        case 8:
            unpackRow8(row, dst, width, black, io->agc.shift, maxValue);
            break;
        case 10:
            bayer::unpackRow10(row, dst, width, io->stride, black,
                               io->agc.shift, maxValue);
            break;
        case 12:
            unpackRow12(row, dst, width, black, io->agc.shift, maxValue);
            break;
        case 14:
            unpackRow14(row, dst, width, black, io->agc.shift, maxValue);
            break;
        default:
            unpackRow16(row, dst, width, black, io->agc.shift, maxValue);
            break;
        }
    }

    QImage image(width, height, QImage::Format_RGB32);
    bayer::DemosaicParams params;
    params.display = io->display.data();
    params.agc = io->agcLut.data();
    params.black = black;
    params.maxValue = maxValue;
    params.redGain = kRedGain;
    params.blueGain = kBlueGain;
    quint64 green = 0U;
    for (int y = 0; y < height; ++y) {
        std::uint32_t* scan =
            reinterpret_cast<std::uint32_t*>(image.scanLine(y));
        green += bayer::demosaicRow(io->lanes.data(), width, height, y,
                                    params, scan);
    }
    io->agc.update(static_cast<std::uint32_t>(green
                    / static_cast<quint64>(width) / static_cast<quint64>(height)));
    return image;
}

void V4l2FrameSource::threadLoop()
{
    Impl* io = m_impl;

    while (!m_stop.load(std::memory_order_acquire)) {
        pollfd pfd{io->fd, POLLIN, 0};
        const int ready = ::poll(&pfd, 1, 200);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            setError(QStringLiteral("poll: %1")
                         .arg(QString::fromLocal8Bit(std::strerror(errno))));
            break;
        }
        if (ready == 0)
            continue;                     // stop-flag check window

        v4l2_plane planes[VIDEO_MAX_PLANES]{};
        v4l2_buffer buffer{};
        buffer.type = io->mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                                 : V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (io->mplane) {
            buffer.length = 1;
            buffer.m.planes = planes;
        }
        if (::ioctl(io->fd, VIDIOC_DQBUF, &buffer) < 0) {
            if (errno == EAGAIN)
                continue;
            setError(QStringLiteral("VIDIOC_DQBUF: %1")
                         .arg(QString::fromLocal8Bit(std::strerror(errno))));
            break;
        }
        // Block boundary: HW completion -> app dequeue.
        const qint64 dequeuedMs = monoMsNow();

        // Kernel timestamp, CLOCK_MONOTONIC (the driver's default on these
        // nodes) — the same clock monoMsNow() reads, so the metrics deltas
        // are meaningful. Do not "fix" it to wall time.
        const qint64 captureMs =
            static_cast<qint64>(buffer.timestamp.tv_sec) * 1000LL +
            static_cast<qint64>(buffer.timestamp.tv_usec) / 1000LL;

        const std::size_t bytesUsed =
            io->mplane ? static_cast<std::size_t>(planes[0].bytesused)
                       : static_cast<std::size_t>(buffer.bytesused);
        const std::uint8_t* src =
            static_cast<const std::uint8_t*>(io->buffers[buffer.index].data);
        const QImage image = convertFrame(src, bytesUsed);

        // Requeue immediately after the synchronous conversion (the
        // reference's rule): a starved queue drops frames, it never stalls.
        v4l2_plane qplanes[VIDEO_MAX_PLANES]{};
        v4l2_buffer qbuffer{};
        qbuffer.type = buffer.type;
        qbuffer.memory = V4L2_MEMORY_MMAP;
        qbuffer.index = buffer.index;
        if (io->mplane) {
            qbuffer.length = 1;
            qbuffer.m.planes = qplanes;
        }
        if (::ioctl(io->fd, VIDIOC_QBUF, &qbuffer) < 0) {
            setError(QStringLiteral("VIDIOC_QBUF: %1")
                         .arg(QString::fromLocal8Bit(std::strerror(errno))));
            break;
        }

        if (image.isNull())
            continue;                     // undecodable MJPEG frame: drop

        const qint64 convertedMs = monoMsNow();
        {
            QMutexLocker lock(&m_mutex);
            m_latest.image = image;
            m_latest.valid = true;
            ++m_sequence;
            m_latest.sequence = m_sequence;
            m_latest.captureMs = captureMs;
            m_latest.dequeuedMs = dequeuedMs;
            m_latest.convertedMs = convertedMs;
            m_latest.grabMs = 0;
            m_latest.publishedMs = 0;
            m_latest.deliveredMs = 0;
            m_latest.shownMs = 0;
            m_latest.timestampMs = captureMs;
        }
    }

    m_running.store(false, std::memory_order_release);
}

} // namespace evision

#else // !Q_OS_LINUX

namespace evision {

struct V4l2FrameSource::Impl {};

V4l2FrameSource::V4l2FrameSource(QObject* parent) : FrameSource(parent) {}
V4l2FrameSource::V4l2FrameSource(const Config& cfg, QObject* parent)
    : FrameSource(parent), m_config(cfg) {}
V4l2FrameSource::~V4l2FrameSource() = default;

void V4l2FrameSource::setError(const QString& text)
{
    QMutexLocker lock(&m_mutex);
    m_error = text;
}

QString V4l2FrameSource::lastError() const
{
    QMutexLocker lock(&m_mutex);
    return m_error;
}

bool V4l2FrameSource::open(const QString&)
{
    setError(QStringLiteral("V4L2 capture is Linux-only"));
    return false;
}

void V4l2FrameSource::close() {}

Frame V4l2FrameSource::grabFrame()
{
    return Frame{};
}

QImage V4l2FrameSource::convertFrame(const std::uint8_t*, std::size_t)
{
    return QImage();
}

bool V4l2FrameSource::probeDevice(const QString&, DeviceInfo* out, QString* error)
{
    if (out != nullptr)
        *out = DeviceInfo{};
    if (error != nullptr)
        *error = QStringLiteral("V4L2 discovery is Linux-only");
    return false;
}

QVector<V4l2FrameSource::DeviceInfo> V4l2FrameSource::enumerateDevices(QString* error)
{
    if (error != nullptr)
        *error = QStringLiteral("V4L2 discovery is Linux-only");
    return {};
}

QVector<V4l2FrameSource::CsiDevice> V4l2FrameSource::enumerateCsiDevices(
    QString* error)
{
    if (error != nullptr)
        *error = QStringLiteral("V4L2 discovery is Linux-only");
    return {};
}

QVector<V4l2FrameSource::ControlInfo> V4l2FrameSource::controls() const
{
    return {};
}

bool V4l2FrameSource::setControl(int, int)
{
    return false;
}

void V4l2FrameSource::startWorker() {}

void V4l2FrameSource::threadLoop() {}

} // namespace evision

#endif // Q_OS_LINUX

// The mode roster helpers are pure string/config logic shared by both
// branches (the Input Source row builds its three combos from them even
// on Windows, where open() is a stub).
namespace evision {

QString V4l2FrameSource::formatLabel(const QString& fourcc)
{
    // Driver fourcc -> what the input line shows. Raw Bayer is not a
    // "format + fps" stream the way UVC is, so the CSI-2 combos list the
    // sensor's packing (8 / packed 10 / 12 / 14 / 16-bit) instead.
    const QString upper = fourcc.trimmed().toUpper();
    if (upper == QLatin1String("RGGB"))
        return QStringLiteral("SRGGB8");
    if (upper == QLatin1String("PRAA"))
        return QStringLiteral("SRGGB10P");
    if (upper == QLatin1String("PRCC"))
        return QStringLiteral("SRGGB12P");
    if (upper == QLatin1String("PREE"))
        return QStringLiteral("SRGGB14P");
    if (upper == QLatin1String("RG16"))
        return QStringLiteral("SRGGB16");
    return fourcc;
}

int V4l2FrameSource::labelBits(const QString& label)
{
    // "SRGGB10P" -> 10: the digits right after the SRGGB prefix.
    const QString upper = label.trimmed().toUpper();
    if (!upper.startsWith(QLatin1String("SRGGB")))
        return 0;
    int end = 5;
    while (end < upper.size() && upper.at(end).isDigit())
        ++end;
    bool ok = false;
    const int bits = upper.mid(5, end - 5).toInt(&ok);
    if (!ok)
        return 0;
    return (bits == 8 || bits == 10 || bits == 12 || bits == 14 || bits == 16)
               ? bits
               : 0;
}

QString V4l2FrameSource::modeLabel(const FormatInfo& fmt, const Rate& rate)
{
    // CSI-2 nodes advertise no frame intervals (fps stays 0): show just
    // the format and size, "SRGGB8 : 1920x1080"; a trailing "/0" would
    // read as a real number the driver never gave.
    if (rate.fps <= 0) {
        return QStringLiteral("%1 : %2x%3")
            .arg(formatLabel(fmt.fourcc))
            .arg(rate.size.width())
            .arg(rate.size.height());
    }
    return QStringLiteral("%1 : %2x%3/%4")
        .arg(formatLabel(fmt.fourcc))
        .arg(rate.size.width())
        .arg(rate.size.height())
        .arg(rate.fps);
}

QString V4l2FrameSource::modeKey(const QString& fourcc, const QSize& size,
                                 int fps)
{
    return QStringLiteral("%1:%2x%3:%4")
        .arg(fourcc)
        .arg(size.width())
        .arg(size.height())
        .arg(fps);
}

bool V4l2FrameSource::modeToConfig(const QString& key, Config* cfg)
{
    if (cfg == nullptr)
        return false;
    const QStringList parts = key.split(QLatin1Char(':'));
    if (parts.size() != 3)
        return false;
    const QString fourcc = parts.at(0).trimmed().toUpper();
    const QStringList wh = parts.at(1).split(QLatin1Char('x'));
    bool wOk = false;
    bool hOk = false;
    bool fOk = false;
    const int w = wh.size() == 2 ? wh.at(0).toInt(&wOk) : 0;
    const int h = wh.size() == 2 ? wh.at(1).toInt(&hOk) : 0;
    const int fps = parts.at(2).toInt(&fOk);
    if (!wOk || !hOk || w <= 0 || h <= 0)
        return false;

    if (fourcc == QLatin1String("MJPG")) {
        cfg->format = Config::Format::Mjpeg;
    } else if (fourcc == QLatin1String("YUYV")
               || fourcc == QLatin1String("UYVY")) {
        cfg->format = Config::Format::Yuyv;
    } else if (fourcc == QLatin1String("SRGGB8")
               || fourcc == QLatin1String("RGGB")) {
        // CSI-2 Bayer packing: the kind (Csi2) is chosen by the caller,
        // only bit depth travels through the mode token.
        cfg->bits = 8;
    } else if (fourcc == QLatin1String("SRGGB10P")
               || fourcc == QLatin1String("PRAA")) {
        cfg->bits = 10;
    } else if (fourcc == QLatin1String("SRGGB12P")
               || fourcc == QLatin1String("PRCC")) {
        cfg->bits = 12;
    } else if (fourcc == QLatin1String("SRGGB14P")
               || fourcc == QLatin1String("PREE")) {
        cfg->bits = 14;
    } else if (fourcc == QLatin1String("SRGGB16")
               || fourcc == QLatin1String("RG16")) {
        cfg->bits = 16;
    } else {
        return false;   // a pixel format Config cannot open
    }
    cfg->width = w;
    cfg->height = h;
    cfg->fps = fOk ? fps : 0;
    return true;
}

} // namespace evision

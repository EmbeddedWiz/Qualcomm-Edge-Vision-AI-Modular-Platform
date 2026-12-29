#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace evision::core {

/// Pixel layout of the buffer. Only formats that at least one real backend can
/// produce are listed; extend deliberately, not speculatively.
enum class PixelFormat : std::uint16_t {
    Unknown = 0,
    Gray8,
    RGB24,
    BGR24,
    RGBA32,
    BGRA32,
    NV12,
};

enum class ColorSpace : std::uint8_t {
    Unknown = 0,
    SRGB,
    BT601,
    BT709,
};

enum class ColorRange : std::uint8_t {
    Unknown = 0,
    Full,
    Limited,
};

/// How the pixel memory is owned. DMA-BUF is declared now because the Radxa
/// capture path will need it, but only the CPU variant is exercised today.
enum class MemoryType : std::uint8_t {
    Cpu = 0,
    DmaBuf,
};

struct Plane {
    std::size_t offset = 0;
    std::uint32_t stride = 0;
};

struct CpuBuffer {
    /// Shared read-only byte storage. The frame owns its pixels; consumers must
    /// not mutate them.
    std::shared_ptr<const std::vector<std::byte>> bytes;

    /// Borrowed pixels: a raw pointer plus the owner that keeps them alive.
    /// Producers fill this INSTEAD of `bytes` when they can hand out memory
    /// they already have — a DMA-mapped capture buffer, the producer's own
    /// QImage, ... . The bus rule is zero-copy: no memcpy anywhere in the
    /// pixel path; DMA wherever the hardware offers it.
    const std::byte* data = nullptr;
    std::size_t size = 0;
    std::shared_ptr<const void> owner;
};

/// Placeholder for the imported DMA-BUF lease. Kept minimal on purpose: it is
/// filled in when the V4L2/libcamera backend is implemented on the board.
struct DmaBufBuffer {
    int fd = -1;
    std::size_t sizeBytes = 0;
};

struct Buffer {
    MemoryType type = MemoryType::Cpu;
    CpuBuffer cpu;
    DmaBufBuffer dma;
    std::array<Plane, 3> planes{};
    std::uint8_t planeCount = 1;
};

/// Immutable frame envelope shared by every subscriber.
///
/// One instance is published to all sinks; subscribers never receive copies of
/// the envelope. `sourceEpoch` identifies the active source generation and is
/// bumped whenever the active source changes.
struct Frame {
    Buffer buffer;

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    PixelFormat format = PixelFormat::Unknown;
    ColorSpace colorSpace = ColorSpace::Unknown;
    ColorRange colorRange = ColorRange::Unknown;

    /// Monotonic within one source session, starts at 0 for the first frame.
    std::uint64_t sequenceNumber = 0;
    /// Capture timestamp in nanoseconds. Clock domain is documented by the
    /// producer; for mock and file sources it is steady_clock.
    std::int64_t timestampNs = 0;

    /// Bus enqueue timestamp in nanoseconds (steady_clock, the same domain
    /// as monoMsNow). A consumer subtracts it from its worker start to see
    /// how long the frame waited after publish — the per-block latency
    /// breakdown.
    std::int64_t publishedNs = 0;

    std::uint64_t sourceId = 0;
    std::uint64_t sourceEpoch = 0;

    /// Pixel-content identity: bumped by the producer only when the pixels
    /// are a NEW image. A still picture re-published on a synthetic clock
    /// keeps one serial, so consumers can skip re-analysis on identical
    /// bytes instead of re-inferring the same still every tick.
    /// 0 = the producer does not track content identity.
    std::uint64_t contentSerial = 0;

    /// Raw CPU bytes, or nullptr for a DMA-BUF frame. Never call this on a
    /// frame whose memory type is not Cpu. Ownership is either `bytes` or
    /// the borrowed `data` + `owner` pair — both are read-only here.
    [[nodiscard]] const std::byte* cpuData() const noexcept
    {
        if (buffer.type != MemoryType::Cpu)
            return nullptr;
        if (buffer.cpu.data != nullptr)
            return buffer.cpu.data;
        return buffer.cpu.bytes ? buffer.cpu.bytes->data() : nullptr;
    }

    /// Size of the memory `cpuData()` points at, in bytes.
    [[nodiscard]] std::size_t cpuSize() const noexcept
    {
        if (buffer.type != MemoryType::Cpu)
            return 0;
        if (buffer.cpu.data != nullptr)
            return buffer.cpu.size;
        return buffer.cpu.bytes ? buffer.cpu.bytes->size() : 0;
    }
};

} // namespace evision::core

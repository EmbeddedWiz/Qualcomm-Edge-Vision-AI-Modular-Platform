#pragma once

#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <thread>

#include "core/FrameSource.h"

namespace evision {

// ------------------------------------------------------------------ #
// V4l2FrameSource — the first LIVE CSI-2 source (show the first live
// CSI-2 camera image inside the existing GUI). Linux/V4L2 only; on
// other platforms open() fails and the video window renders NO SIGNAL.
//
// The path is the one PROVEN on this board by the reference project
// ~/Projects/QCS6490-Camera-DSP-vs-CPU_Real-Time-Processing:
//   1. in-process media-graph routing (sensor -> csiphyN -> csidN ->
//      VFE RDI capture node; same kernel ioctls as its route.cpp, no
//      media-ctl shell-out), Bayer pad format set end to end. The path
//      is walked UP from the chosen capture node, so any of the board's
//      CSI inputs works (the Q6A has 3 CSI inputs — two 2-lane, one
//      4-lane; QCS907x boards up to 16);
//   2. V4L2 multi-planar MMAP capture, 4 buffers, SRGGB10P (the packing
//      that actually streams on the Q6A; the 8-bit SRGGB8 route yields
//      EPIPE / no frames and the reference project warns an 8-bit
//      reading of these modes is invalid); frame transport is DMA-only:
//      the kernel writes frames into the mmap'd buffers, this class
//      never read()s or memcpys a whole frame, and only DQ/QBUF the
//      queue;
//   3. per-frame CPU conversion to RGB32 at the sensor's FULL depth:
//      black pedestal, AGC shift, bilinear RGGB demosaic, fixed white
//      balance, gamma 2.2 — the reference CPU engine's arithmetic, with
//      an AArch64 NEON row path (video/BayerConvert.h). The RAW10 low
//      bits are kept (honest 10 bits) through unpack, demosaic and white
//      balance; only the final tone-curve step is 8 bit, so the frame
//      leaves as RGB32 and consumers never convert
//      it again.
//
// This is the TEMPORARY minimal variant: one worker
// thread, one QImage copy, no DMA-BUF/zero-copy, no BufferLease, no
// InputManager — the architecture stage (D-048…D-054) comes later and
// replaces this class behind the same FrameSource API.
//
// Threading: open()/close() run on the caller (GUI) thread; the worker
// only dequeues, converts and stores the latest frame under m_mutex.
// grabFrame() takes the latest (no I/O, bounded) and stamps
// deliveredMs. The desk's dark/noisy picture right now is expected
// (insufficient room light; do NOT touch exposure/gain).
// ------------------------------------------------------------------ #
class V4l2FrameSource : public FrameSource {
    Q_OBJECT
public:
    struct Config {
        // Two V4L2 flavours behind one source:
        //   Csi2 — Qualcomm mplane node, Bayer raw, in-process media routing
        //          (the proven board path: /dev/video9, /dev/media0);
        //   Usb  — UVC single-plane node, YUYV/UYVY/MJPEG (prototyping on a
        //          webcam, enabled on the VM).
        // Auto reads the node's sysfs name: "msm_*" = Csi2, anything else Usb.
        enum class Kind { Auto, Csi2, Usb };
        // UVC transfer format (Usb only). YUYV is the CPU-cheap default;
        // MJPEG is ~7x lighter on the bus — use it when the link drops
        // isochronous packets (the VM's old USB 2.0 controller did).
        enum class Format { Auto, Yuyv, Mjpeg };

        QString device = QStringLiteral("/dev/video9");   // msm_vfe3_video0
        QString media  = QStringLiteral("/dev/media0");
        int width = 640;
        int height = 480;
        // Raw Bayer bit depth (Csi2 only). 0 = AUTO: the maximum depth the
        // SENSOR's pad advertises — the only truthful source of this number
        // (the VFE also advertises 12/14, but imx219 delivers 10).
        // 8/10/12/14/16 pin a depth explicitly. On the Q6A
        // only 8 and 10 are proven: packed 10 (pRAA) is the working route,
        // 8/12/14 end in EPIPE (EF-06).
        int bits = 0;
        int buffers = 4;
        Kind kind = Kind::Auto;
        Format format = Format::Auto;
        // Usb only: requested frame rate (0 = driver default). Applied
        // with VIDIOC_S_PARM; a driver that ignores S_PARM keeps its own
        // rate and open() still succeeds.
        int fps = 0;
        // Usb only: mirror the picture about the vertical axis. Some
        // laptop-camera modules deliver a sensor-native mirrored image
        // (the vendor driver flips it; uvcvideo does not) — the user
        // saw a mirror on the VM's HP module. Live-togglable.
        bool mirror = false;
    };

    // One UVC user control, read live from the device (Usb only). type:
    //   1 = integer slider, 2 = boolean, 3 = menu. The value is the
    //   camera's CURRENT value, so poll controls() to follow changes the
    //   camera makes itself (auto exposure, auto white balance).
    struct ControlInfo {
        int id = 0;
        QString name;
        int type = 0;
        int minimum = 0;
        int maximum = 0;
        int step = 1;
        int defaultValue = 0;
        int value = 0;
        int flags = 0;             // V4L2_CTRL_FLAG_* (READ_ONLY/SLIDER/…)
        bool inactive = false;     // currently driven by an auto mode
        QStringList menu;          // menu item names when type == 3
    };

    // ---- Discovery (Linux/V4L2; empty on other platforms) ----------
    // Everything the Input Source panel can know about a node WITHOUT
    // streaming it: QUERYCAP identity plus the pixel formats, frame
    // sizes and best frame rate the driver advertises. The panel shows
    // this before the user presses Start, so a camera is never "just a
    // path" (its types and everything known about it).
    // One stream the driver advertises for a size: the Input Source rows
    // offer format / resolution / rate as three dependent combos — every
    // rate entry is exactly one selectable mode.
    struct Rate {
        QSize size;
        int fps = 0;
    };
    struct FormatInfo {
        QString fourcc;            // "YUYV", "MJPG", ...
        QString description;       // driver's own description
        QVector<QSize> sizes;      // discrete sizes, or min+max when stepwise
        int maxFps = 0;            // best rate of the largest size
        QVector<Rate> rates;       // size+fps per discrete interval
    };
    struct DeviceInfo {
        QString node;              // /dev/videoN
        QString name;              // card
        QString driver;            // "uvcvideo"
        QString bus;               // "usb-0000:00:14.0-1/input0"
        QString version;           // "6.8.0"
        bool capture = false;      // has CAPTURE / CAPTURE_MPLANE (not metadata)
        bool streaming = false;    // has CAP_STREAMING
        QVector<FormatInfo> formats;
    };

    // Scan /dev/video* and return CAPTURE nodes only (a UVC camera
    // usually exposes a capture node plus a metadata node; the latter
    // is skipped). `error` receives a reason when nothing usable is
    // found. Opens each node briefly — never STREAMON.
    static QVector<DeviceInfo> enumerateDevices(QString* error = nullptr);
    // One CSI-2 camera found on the board: a media graph with a capture
    // node and a real sensor upstream (the Input Source CSI-2 connector,
    // same row style as USB/IP). `sensor` is the sensor
    // entity name ("imx219 20-0010"); `formats` come from probeDevice on
    // the capture node (the Bayer fourccs the driver advertises). The
    // walk is the same as routeCamera's, read-only (no link changes).
    struct CsiDevice {
        QString node;      // /dev/videoN (capture)
        QString media;     // /dev/mediaN
        QString sensor;    // upstream sensor entity name
        QString name;      // capture entity name (msm_vfe3_video0)
        QVector<FormatInfo> formats;
    };
    static QVector<CsiDevice> enumerateCsiDevices(QString* error = nullptr);
    // CSI-2 connector diagnosis, independent of any camera open. The
    // Q6A's camss blocks (CSIPHY/CSID/VFE) are part of the base board:
    // they exist whether or not a sensor is plugged in. "No CSI-2 camera
    // found" alone cannot tell the operator which case they are in, so
    // this walks the media graph read-only and reports the hardware
    // separately from the physical camera. The Input Source panel shows
    // NoSensor as "hardware OK - camera not connected" instead of a
    // generic error, and --csi-diag prints the same state.
    struct CsiHardwareState {
        enum class Status {
            Unknown,        // /dev/media* unreadable (non-Linux or no driver)
            HardwareAbsent, // no Qualcomm camss entities on this board
            NoSensor,       // camss present, no sensor entity on any CSIPHY
            SensorPresent   // at least one sensor entity linked into CSIPHY
        };
        Status status = Status::Unknown;
        QString media;       // first camss media device inspected
        QString details;     // one-line human-readable diagnosis
        QStringList sensors; // sensor entity names found upstream of CSIPHY
        int csiphy = 0;      // camss entity counts (0 when absent)
        int csid = 0;
        int vfe = 0;
    };
    static CsiHardwareState csiHardwareState();
    // Probe ONE node. Returns false only when the node cannot be
    // opened/queried; a non-capture node returns true with capture=false.
    static bool probeDevice(const QString& node, DeviceInfo* out,
                            QString* error = nullptr);
    // Display helpers for the Input Source mode combos: "MJPG",
    // "1280x720", and a stable persistence token "MJPG:1280x720:30".
    // modeToConfig maps a token back onto a Config;
    // false = this Format/rate pair is not one the source can open.
    static QString modeLabel(const FormatInfo& fmt, const Rate& rate);
    static QString modeKey(const QString& fourcc, const QSize& size, int fps);
    static bool modeToConfig(const QString& modeKey, Config* cfg);
    // Raw-Bayer display name for the CSI-2 mode combos:
    // "RGGB" -> "SRGGB8", "pRAA" -> "SRGGB10P", "pRCC" -> "SRGGB12P",
    // "pREE" -> "SRGGB14P"; anything else unchanged.
    static QString formatLabel(const QString& fourcc);
    // Bit depth encoded in a mode label ("SRGGB10P" -> 10); 0 = unknown.
    // The Input Source groups Bayer modes by it and offers the maximum
    // the sensor supports (the maximum color bit depth).
    static int labelBits(const QString& label);

    explicit V4l2FrameSource(QObject* parent = nullptr);
    explicit V4l2FrameSource(const Config& cfg, QObject* parent = nullptr);
    ~V4l2FrameSource() override;

    // Empty spec = current config. A "<W>x<H>" spec (VideoToolbar preset)
    // re-opens at that size; an already-open source with an empty spec is
    // left alone (several views share one source).
    bool open(const QString& spec = QString()) override;
    void close() override;
    Frame grabFrame() override;

    bool isOpen() const { return m_running.load(std::memory_order_acquire); }
    QString lastError() const;
    QSize frameSize() const { return m_size; }
    Config config() const { return m_config; }

    // UVC control plane (Usb only; empty for CSI-2 or a closed source).
    // Safe to call from the GUI thread while the worker streams: the
    // calls are plain V4L2 control ioctls on the same fd.
    QVector<ControlInfo> controls() const;
    bool setControl(int id, int value);

    // Horizontal mirror (Usb only), safe to flip while streaming: the
    // conversion reads the flag per frame, no re-open. The flip is ALSO
    // written into the config, so a host that re-opens from config()
    // keeps the user's choice (a live flip used to vanish on re-open).
    void setMirror(bool on)
    {
        m_mirror.store(on, std::memory_order_relaxed);
        m_config.mirror = on;
    }
    bool mirror() const { return m_mirror.load(std::memory_order_relaxed); }

private:
    void startWorker();
    void setError(const QString& text);
    void threadLoop();
    // One captured buffer -> RGB32. Branches on the negotiated backend:
    // Bayer demosaic (Csi2) or YUYV/UYVY/MJPEG (Usb).
    QImage convertFrame(const std::uint8_t* data, std::size_t bytesUsed);

    struct Impl;                       // V4L2 handles live there (cpp-only)
    Impl* m_impl = nullptr;

    Config m_config;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_mirror{false};   // Usb horizontal flip (live)

    mutable QMutex m_mutex;            // guards m_latest/m_sequence/m_size/m_error
    Frame m_latest;
    quint64 m_sequence = 0;
    QSize m_size;
    QString m_error;
};

} // namespace evision

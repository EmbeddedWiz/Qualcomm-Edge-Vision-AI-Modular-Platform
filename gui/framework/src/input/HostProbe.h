#pragma once

#include <QString>
#include <QUrl>
#include <QVector>

namespace evision {

// ------------------------------------------------------------------ #
// HostProbe — two-level diagnosis of an IP camera address.
//
// When a camera is powered off its home router may still answer for the
// address, so the diagnosis is split in two: (1) check that the address
// answers at all (ICMP echo), then (2) check the address with the
// camera's own protocols (ONVIF and others). The report states these as
// facts: part 1 "the host answers" (which may well be the router), part
// 2 which protocol on this host answered or did not.
//
// Level 1: ICMP echo via the system `ping` (no raw-socket privileges).
// Level 2, per port reached: plain/TLS RTSP OPTIONS, plain/TLS HTTP
// GET (status only, no credentials — 401 is itself a protocol answer),
// and one WS-Discovery pass filtered to this host.
// ------------------------------------------------------------------ #
struct HostProbeReport {
    struct Probe {
        QString name;      // RTSP / HTTP / ONVIF
        int port = 0;
        bool tcpOpen = false;
        QString behavior;  // what the protocol did, in operator words
    };
    QString host;
    bool pingAnswered = false;
    QString pingText;      // raw ping outcome line
    QVector<Probe> probes;
    QString onvifText;     // WS-Discovery outcome for this host
};

class HostProbe {
public:
    // BLOCKS (ping + up to 7 TCP/protocol probes + WS-Discovery): call
    // from a worker thread — the UI never waits for the network (D-042).
    static HostProbeReport run(const QUrl& url, int timeoutMs = 900);

    // The operator report: part 1 "host answers", part 2 "protocol X on
    // this host <behaviour>". Pure — unit-tested without hardware.
    static QString formatReport(const HostProbeReport& report);

private:
    static bool tcpOpen(const QString& host, int port, int timeoutMs);
};

} // namespace evision

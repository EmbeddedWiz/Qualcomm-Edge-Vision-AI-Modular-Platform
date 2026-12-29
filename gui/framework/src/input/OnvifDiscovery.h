#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

namespace evision {

// One camera that answered a WS-Discovery Probe. endpoint = the XAddrs
// device-service URL (the ONVIF entry point); address = its host — what
// the Input Source tree shows next to the name.
struct OnvifDevice {
    QString name;      // onvif://.../name/<x> scope, else the host
    QString address;   // host part of the endpoint
    QString endpoint;  // device service URL (http://ip/onvif/device_service)
    QString types;
};

// ------------------------------------------------------------------ #
// OnvifDiscovery — WS-Discovery client (UDP multicast 239.255.255.250
// port 3702): sends a Probe (NetworkVideoTransmitter) and collects
// ProbeMatches. This is the broadcast-announcement camera search; the
// manual RTSP registration in the IP page covers cameras that do not
// announce themselves.
//
// discover() BLOCKS for up to timeoutMs on purpose — the host runs it
// in a worker thread and feeds the list back to the GUI (D-042: the UI
// never waits for the network). parseProbeMatch() is split out so the
// wire format is unit-tested without hardware.
// ------------------------------------------------------------------ #
class OnvifDiscovery {
public:
    // Multicast probe + collect. An empty result is not an error (no
    // camera on the LAN); error is set only when the socket itself
    // failed (e.g. blocked by a firewall).
    static QVector<OnvifDevice> discover(int timeoutMs = 2000,
                                         QString* error = nullptr);

    // Parse one ProbeMatches datagram (may carry several matches).
    static QVector<OnvifDevice> parseProbeMatch(const QByteArray& xml);

    // The Probe envelope (MessageID is fresh on every call).
    static QByteArray probeMessage();
};

} // namespace evision

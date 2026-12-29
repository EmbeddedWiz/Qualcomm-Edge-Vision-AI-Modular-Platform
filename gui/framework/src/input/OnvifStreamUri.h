#pragma once

#include <QByteArray>
#include <QString>

#include "input/OnvifDiscovery.h"

namespace evision {

// ------------------------------------------------------------------ #
// OnvifStreamUri — turns a discovered ONVIF device into a PLAYABLE
// stream URL, so a Scan can add cameras that already work (the stream
// URL is resolved over ONVIF; credentials come from QSettings).
//
// Two SOAP calls against the device service from OnvifDevice::endpoint:
//   1. GetProfiles (Media1)          -> first ProfileToken
//   2. GetStreamUri (Media1)         -> the RTSP URI of that profile
// WS-Security UsernameToken (PasswordDigest = B64(SHA1(nonce + created +
// password))) is attached when credentials are given; some cameras answer
// without it (the anonymous profiles), most refuse. Cameras that reject
// the token with 401 get ONE retry over plain HTTP Basic auth — consumer
// firmwares (e.g. Android cameras on :8000) accept only Basic, strict
// ONVIF devices accept only the token. HTTPS endpoints are accepted with a
// self-signed certificate when `insecure` is set.
//
// streamUri() BLOCKS (it is called from the scan worker thread, D-042:
// the UI never waits for the network). The two parsers and the security
// header are static so the wire format is unit-testable without hardware.
// ------------------------------------------------------------------ #
class OnvifStreamUri {
public:
    static bool streamUri(const OnvifDevice& device, const QString& user,
                          const QString& password, bool insecure,
                          int timeoutMs, QString* uri, QString* error);

    // <trt:Profiles ... token="X"> — the first token of the reply.
    static QString firstProfileToken(const QByteArray& xml);
    // <tt:Uri>rtsp://...</tt:Uri> of a GetStreamUri reply.
    static QString streamUriFromXml(const QByteArray& xml);
    // WS-Security UsernameToken header (empty when user is empty).
    static QByteArray securityHeader(const QString& user,
                                     const QString& password,
                                     const QByteArray& nonce,
                                     const QString& created);
    // Bodies of the two requests.
    static QByteArray getProfilesBody();
    static QByteArray getStreamUriBody(const QString& profileToken);
    // The SOAP envelope around one body (+ the security header when set).
    static QByteArray envelope(const QByteArray& body,
                               const QByteArray& security);

private:
    static QByteArray post(const QString& url, const QByteArray& payload,
                           bool insecure, int timeoutMs,
                           QByteArray* reply, QString* error,
                           const QByteArray& authorization = QByteArray(),
                           int* httpStatus = nullptr);
};

} // namespace evision

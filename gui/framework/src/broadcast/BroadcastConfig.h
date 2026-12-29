#pragma once

#include <QString>

// Settings for the minimal GUI broadcast channel (Stage 1):
// the app's desk -> RGB32 -> NV12 -> Venus H.265 -> RTP/UDP.
//
// The feature stays off unless the demo is started with --broadcast; this
// type is the whole persisted surface so a Settings group can be added
// later without touching the pipeline.

namespace evision::broadcast {

struct Config {
    QString host = QStringLiteral("127.0.0.1");
    quint16 port = 5004;
    // The canvas the desk is aspect-fit into. 1080p is the Stage 1 target
    // (1080p30 first, then 1080p60).
    int width = 1920;
    int height = 1080;
    int fps = 30;
    // VBR by default with peak = 2x target; desktop content is easy and
    // pins far below the target.
    int bitrateKbps = 4000;
    int peakKbps = 8000;
    bool cbr = false;
    int gop = 60;

    // "host:port" (port optional, default 5004). IPv4 address or name.
    static bool fromHostPort(const QString& spec, Config* config,
                             QString* error)
    {
        Config parsed;
        const QString text = spec.trimmed();
        if (text.isEmpty()) {
            if (error)
                *error = QStringLiteral("empty host");
            return false;
        }
        const int colon = text.lastIndexOf(QLatin1Char(':'));
        QString host = text;
        if (colon > 0) {
            bool ok = false;
            const int port = text.mid(colon + 1).toInt(&ok);
            if (!ok || port < 1 || port > 65535) {
                if (error)
                    *error = QStringLiteral("bad port in \"%1\"").arg(spec);
                return false;
            }
            host = text.left(colon);
            parsed.port = quint16(port);
        }
        if (host.isEmpty()) {
            if (error)
                *error = QStringLiteral("empty host in \"%1\"").arg(spec);
            return false;
        }
        parsed.host = host;
        if (config)
            *config = parsed;
        return true;
    }
};

} // namespace evision::broadcast

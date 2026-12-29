#include "UrlTools.h"

#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

namespace evision::social {
namespace {

const QRegularExpression& idPattern()
{
    // Public YouTube ids are 11 chars today but the length is not a
    // contract; six is the practical minimum seen in old links.
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]{6,}$"));
    return re;
}

bool isYoutubeHost(const QString& host)
{
    const QString h = host.toLower();
    return h == QLatin1String("youtu.be")
        || h.endsWith(QLatin1String(".youtu.be"))
        || h == QLatin1String("youtube.com")
        || h.endsWith(QLatin1String(".youtube.com"))
        || h == QLatin1String("youtube-nocookie.com")
        || h.endsWith(QLatin1String(".youtube-nocookie.com"));
}

QString cleanId(const QString& candidate)
{
    const QString s = candidate.trimmed();
    return idPattern().match(s).hasMatch() ? s : QString();
}

bool isShortHost(const QString& host)
{
    const QString h = host.toLower();
    return h == QLatin1String("youtu.be")
        || h.endsWith(QLatin1String(".youtu.be"));
}

QString idFromPath(const QString& path)
{
    // /live/<id>, /shorts/<id>, /embed/<id>, /v/<id>, /watch/<id>.
    static const QRegularExpression re(
        QStringLiteral("/(?:live|shorts|embed|v|watch)/([A-Za-z0-9_-]{6,})"));
    const auto m = re.match(path);
    return m.hasMatch() ? cleanId(m.captured(1)) : QString();
}

QString idFromShortPath(const QString& path)
{
    // youtu.be/<id>[/...]
    QString p = path;
    if (p.startsWith(QLatin1Char('/')))
        p.remove(0, 1);
    const int slash = p.indexOf(QLatin1Char('/'));
    if (slash >= 0)
        p = p.left(slash);
    return cleanId(p);
}

QUrl normalizedUrl(const QString& text)
{
    // fromUserInput turns "youtu.be/x" into a usable URL without needing
    // a scheme; a full https URL is kept as-is.
    return QUrl::fromUserInput(text);
}

} // namespace

bool handles(const QString& url)
{
    const QString text = url.trimmed();
    if (text.isEmpty())
        return false;
    if (!text.contains(QLatin1Char('/')) && !text.contains(QLatin1Char('.')))
        return idPattern().match(text).hasMatch();

    const QUrl u = normalizedUrl(text);
    if (!u.isValid() || !isYoutubeHost(u.host()))
        return false;
    if (!idFromPath(u.path()).isEmpty())
        return true;
    if (isShortHost(u.host()) && !idFromShortPath(u.path()).isEmpty())
        return true;
    return !cleanId(QUrlQuery(u).queryItemValue(QStringLiteral("v"))).isEmpty();
}

QString videoId(const QString& url)
{
    const QString text = url.trimmed();
    if (text.isEmpty())
        return QString();

    if (!text.contains(QLatin1Char('/')) && !text.contains(QLatin1Char('.')))
        return cleanId(text);

    const QUrl u = normalizedUrl(text);
    if (!u.isValid() || !isYoutubeHost(u.host()))
        return QString();

    const QString fromPath = idFromPath(u.path());
    if (!fromPath.isEmpty())
        return fromPath;

    if (isShortHost(u.host())) {
        const QString fromShort = idFromShortPath(u.path());
        if (!fromShort.isEmpty())
            return fromShort;
    }

    return cleanId(QUrlQuery(u).queryItemValue(QStringLiteral("v")));
}

QString canonicalUrl(const QString& url)
{
    const QString id = videoId(url);
    return id.isEmpty() ? QString()
                        : QStringLiteral("https://www.youtube.com/watch?v=") + id;
}

QString displayName(const QString& url)
{
    const QString id = videoId(url);
    return id.isEmpty() ? QString() : QStringLiteral("YouTube live ") + id;
}

QString maskedUrl(const QString& url)
{
    const QUrl u = normalizedUrl(url);
    if (!u.isValid() || u.scheme().isEmpty() || u.host().isEmpty())
        return QStringLiteral("(invalid url)");
    const QString port = u.port() > 0 ? QStringLiteral(":") + QString::number(u.port())
                                      : QString();
    return u.scheme() + QStringLiteral("://") + u.host() + port + QStringLiteral("/...");
}

} // namespace evision::social

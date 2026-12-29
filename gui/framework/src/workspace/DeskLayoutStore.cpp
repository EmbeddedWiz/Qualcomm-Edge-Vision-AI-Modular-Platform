#include "workspace/DeskLayoutStore.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace evision {

namespace {
constexpr int kVersion = 1;

QJsonObject toObject(const SavedWindow& w)
{
    QJsonObject o;
    o["type"] = w.type;
    o["collapsed"] = w.collapsed;
    o["x"] = w.rect.x();
    o["y"] = w.rect.y();
    o["w"] = w.rect.width();
    o["h"] = w.rect.height();
    return o;
}

SavedWindow fromObject(const QJsonObject& o)
{
    SavedWindow w;
    w.type = o.value("type").toString();
    w.collapsed = o.value("collapsed").toBool();
    w.rect = QRect(o.value("x").toInt(), o.value("y").toInt(),
                   o.value("w").toInt(), o.value("h").toInt());
    return w;
}
} // namespace

QVector<SavedWindow> SavedDesk::windowsOf(const QString& type) const
{
    QVector<SavedWindow> out;
    for (const SavedWindow& w : windows)
        if (w.type == type)
            out.append(w);
    return out;
}

bool DeskLayoutStore::save(const QString& path, const SavedDesk& desk)
{
    QJsonObject root;
    root["version"] = kVersion;
    root["locked"] = desk.locked;
    // Additive keys: an old file lacks them (false by default) and an old
    // reader ignores them — the version stays 1.
    root["mainMaximized"] = desk.mainMaximized;
    root["mainMinimized"] = desk.mainMinimized;
    if (!desk.mainRect.isEmpty()) {
        QJsonObject main;
        main["x"] = desk.mainRect.x();
        main["y"] = desk.mainRect.y();
        main["w"] = desk.mainRect.width();
        main["h"] = desk.mainRect.height();
        root["main"] = main;
    }
    QJsonArray wins;
    for (const SavedWindow& w : desk.windows)
        wins.append(toObject(w));
    root["windows"] = wins;

    QDir().mkpath(QFileInfo(path).absolutePath());
    // QSaveFile writes a temporary file and commits it atomically: a crash
    // mid-save can no longer leave a truncated desk.json that load() would
    // reject (the user's layout would silently revert to defaults).
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    const QByteArray bytes =
        QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size())
        return false;
    return f.commit();
}

SavedDesk DeskLayoutStore::load(const QString& path)
{
    SavedDesk out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return out;   // missing file = no error: the default desk applies
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return out;   // corrupt / not JSON -> default desk
    const QJsonObject root = doc.object();
    if (root.value("version").toInt() != kVersion)
        return out;   // unknown version: never mix schemas
    out.valid = true;
    out.locked = root.value("locked").toBool();
    out.mainMaximized = root.value("mainMaximized").toBool();
    out.mainMinimized = root.value("mainMinimized").toBool();
    const QJsonObject main = root.value("main").toObject();
    if (main.contains("w") && main.contains("h"))
        out.mainRect = QRect(main.value("x").toInt(), main.value("y").toInt(),
                             main.value("w").toInt(), main.value("h").toInt());
    for (const QJsonValue& v : root.value("windows").toArray()) {
        const SavedWindow w = fromObject(v.toObject());
        if (!w.type.isEmpty() && !w.rect.isNull())
            out.windows.append(w);
    }
    return out;
}

} // namespace evision

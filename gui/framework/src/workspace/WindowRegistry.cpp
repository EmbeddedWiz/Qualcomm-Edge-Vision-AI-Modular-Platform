#include "workspace/WindowRegistry.h"

#include <algorithm>

namespace evision {

WindowRegistry::WindowRegistry(QObject* parent) : QObject(parent) {}

void WindowRegistry::registerType(const QString& typeId, const QString& title,
                                  ContentFactory f, bool listed)
{
    if (typeId.isEmpty() || !f)
        return;
    TypeDef def;
    def.title = title;
    def.factory = std::move(f);
    def.listed = listed;
    m_types.insert(typeId, def);
}

bool WindowRegistry::hasType(const QString& typeId) const
{
    return m_types.contains(typeId);
}

QStringList WindowRegistry::typeIds() const
{
    QStringList ids = m_types.keys();
    std::sort(ids.begin(), ids.end());   // deterministic order
    return ids;
}

QStringList WindowRegistry::menuTypeIds() const
{
    QStringList ids;
    for (auto it = m_types.constBegin(); it != m_types.constEnd(); ++it)
        if (it->listed)
            ids.append(it.key());
    std::sort(ids.begin(), ids.end());   // deterministic menu order
    return ids;
}

QString WindowRegistry::typeTitle(const QString& typeId) const
{
    auto it = m_types.constFind(typeId);
    return it == m_types.constEnd() ? QString() : it->title;
}

QWidget* WindowRegistry::createContent(const QString& typeId, QObject* parent) const
{
    auto it = m_types.constFind(typeId);
    if (it == m_types.constEnd() || !it->factory)
        return nullptr;
    return it->factory(parent);
}

int WindowRegistry::nextInstanceId(const QString& typeId)
{
    auto it = m_types.find(typeId);
    if (it == m_types.end())
        return 1;
    ++it->created;
    return it->created;
}

int WindowRegistry::instancesCreated(const QString& typeId) const
{
    auto it = m_types.constFind(typeId);
    return it == m_types.constEnd() ? 0 : it->created;
}

} // namespace evision

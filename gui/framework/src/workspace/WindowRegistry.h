#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <functional>

namespace evision {

// ------------------------------------------------------------------ #
// Registry of the window types a Workspace can create.
// New functional modules register their type here and hand over a
// content factory; the workspace engine itself never changes.
// Each type supports multiple independent instances.
// The factory's QObject* parent keeps the door open for a future
// external compute core injected over IPC.
// ------------------------------------------------------------------ #
class WindowRegistry : public QObject {
    Q_OBJECT
public:
    using ContentFactory = std::function<QWidget*(QObject* parent)>;

    explicit WindowRegistry(QObject* parent = nullptr);

    // `listed` = shown in the creation menu. Legacy/alias ids stay
    // creatable (saved desks, factories) without a menu row — the
    // Info/Error consoles were merged into ONE visible type.
    void registerType(const QString& typeId, const QString& title,
                      ContentFactory f, bool listed = true);
    bool hasType(const QString& typeId) const;
    QStringList typeIds() const;                      // all, sorted
    QStringList menuTypeIds() const;                  // listed only, sorted
    QString typeTitle(const QString& typeId) const;

    // Builds one content widget for the type. nullptr for unknown types.
    QWidget* createContent(const QString& typeId, QObject* parent) const;

    // 1-based per-type instance counter (drives instance ids "type#n").
    int nextInstanceId(const QString& typeId);
    int instancesCreated(const QString& typeId) const;

private:
    struct TypeDef {
        QString title;
        ContentFactory factory;
        bool listed = true;
        int created = 0;
    };
    QHash<QString, TypeDef> m_types;
};

} // namespace evision

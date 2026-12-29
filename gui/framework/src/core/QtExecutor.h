#pragma once

#include "evision/core/IExecutor.h"

#include <QObject>

#include <functional>
#include <utility>

namespace evision {

/// core::IExecutor that runs its tasks on the owning object's thread (the
/// GUI thread for the video windows) through the Qt event loop.
///
/// Every task is posted as a QUEUED event, so a sink callback never runs on
/// the publishing thread even when the publisher is the GUI thread itself
/// (the FrameBusBridge capture tick). That keeps frame delivery decoupled
/// from capture: a burst is coalesced by the bus queue instead of extending
/// the tick (D-051).
///
/// Thread-safe: submit() may be called from any thread (QMetaObject invokes
/// with a context object are thread-safe). Tasks posted to a destroyed
/// executor are dropped by Qt, never executed.
///
/// Ownership: when the object is held through shared_ptr (the bus Entry
/// keeps a copy), pass NO parent — QObject deleteChildren() plus the
/// shared_ptr destructor would delete it twice (a shutdown crash).
class QtExecutor final : public QObject, public evision::core::IExecutor {
    Q_OBJECT
public:
    explicit QtExecutor(QObject* parent = nullptr) : QObject(parent) {}

    void submit(std::function<void()> task) override
    {
        QMetaObject::invokeMethod(
            this, [task = std::move(task)]() mutable { task(); },
            Qt::QueuedConnection);
    }
};

} // namespace evision

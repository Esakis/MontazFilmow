#pragma once

#include <QObject>
#include <QUrl>
#include <QVariantMap>
#include <QtQmlIntegration/qqmlintegration.h>

namespace montaz::app {

class PanelLayoutStore : public QObject
{
    Q_OBJECT
    QML_ELEMENT

public:
    using QObject::QObject;

    Q_INVOKABLE QVariantMap load(bool applicationMode, const QUrl& testDirectory) const;
    Q_INVOKABLE bool save(bool applicationMode, const QUrl& testDirectory, const QVariantMap& sizes) const;
};

} // namespace montaz::app

// The Qt Quick scene graph backend: Qt's default one in everything but native text, which
// this crate's own glyph node draws (`backend.cpp`). A static plugin, so Qt finds it under the key
// "cleartype" (`QQuickWindow::setSceneGraphBackend`).
#pragma once

// moc's output for this header registers a static plugin (linked into the program), not a DLL's
// entry point. Before any Qt header, so qplugin.h sees it; for this plugin only.
#ifndef QT_STATICPLUGIN
#define QT_STATICPLUGIN
#endif

#include <QtQuick/private/qsgcontextplugin_p.h>

class ClearTypeBackend : public QSGContextPlugin
{
    Q_OBJECT
    // the IID as a literal: moc doesn't expand QSGContextFactoryInterface_iid
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QSGContextFactoryInterface" FILE "backend.json")

public:
    QStringList keys() const override;
    QSGContext* create(const QString& key) const override;
    QSGContextFactoryInterface::Flags flags(const QString& key) const override;
};

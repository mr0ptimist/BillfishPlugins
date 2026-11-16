#include <QtWidgets>
#include <QtQml>
#include <QQuickItem>
#include <QQuickWidget>

static void logLine(const QString &text)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/BillfishBookmarks";
    QDir().mkpath(dir);
    QFile file(dir + "/probe.log");
    if (file.open(QIODevice::Append | QIODevice::Text)) {
        file.write((QDateTime::currentDateTime().toString(Qt::ISODateWithMs) + " " + text + "\n").toUtf8());
    }
}

extern "C" __declspec(dllexport) unsigned long __stdcall StartProbe(void *)
{
    QMetaObject::invokeMethod(qApp, [] {
        QFile commandFile(QDir::tempPath() + "/re/billfish/command.json");
        commandFile.open(QIODevice::ReadOnly);
        const auto command = QJsonDocument::fromJson(commandFile.readAll()).object();
        QJsonObject response{{"nonce", command.value("nonce")}};
        struct SaveResponse {
            QJsonObject &value;
            ~SaveResponse() {
                QSaveFile file(QDir::tempPath() + "/re/billfish/result.json");
                if (file.open(QIODevice::WriteOnly)) { file.write(QJsonDocument(value).toJson()); file.commit(); }
            }
        } save{response};
        QSet<QObject *> seen;
        QList<QObject *> objects;
        std::function<void(QObject *)> collect = [&](QObject *object) {
            if (!object || seen.contains(object)) return;
            seen.insert(object);
            objects << object;
            for (QObject *child : object->children()) collect(child);
            if (auto *item = qobject_cast<QQuickItem *>(object)) for (auto *child : item->childItems()) collect(child);
        };
        collect(qApp);
        for (QWidget *widget : QApplication::topLevelWidgets()) collect(widget);
        for (QWidget *widget : QApplication::allWidgets()) if (auto *quick = qobject_cast<QQuickWidget *>(widget)) collect(quick->rootObject());
        const QString action = command.value("action").toString();
        if (action == "qmltest" || action == "reload") {
            QFile resource(":/bfrightwidget/qml/panel/file/BfVideoFile.qml");
            resource.open(QIODevice::ReadOnly);
            logLine(QString("QRC patched=%1").arg(resource.readAll().contains("bookmarkHost")));
            for (QObject *object : objects) {
                auto *widget = qobject_cast<QQuickWidget *>(object);
                if (!widget) continue;
                QStringList ancestry;
                for (QObject *ancestor = widget->parent(); ancestor; ancestor = ancestor->parent()) ancestry << ancestor->metaObject()->className();
                logLine("QUICK " + QString(widget->metaObject()->className()) + " ancestors=" + ancestry.join("/"));
                if (!ancestry.contains("BFRightWidget")) continue;
                QQmlEngine *engine = widget->engine();
                logLine("IMPORT PATHS " + engine->importPathList().join(";"));
                if (action == "reload") {
                    if (!widget->source().toString().contains("BfVideoFile.qml")) continue;
                    auto *component = new QQmlComponent(engine, widget);
                    resource.seek(0);
                    auto source = resource.readAll();
                    if (command.contains("module")) source.replace("import BillfishBookmarks 1.0", "import " + command["module"].toString().toUtf8() + " 1.0");
                    component->setData(source, widget->source());
                    QObject *root = component->create(widget->rootContext());
                    logLine(QString("RELOAD root=%1 error=%2").arg(root != nullptr).arg(component->errorString()));
                    response["created"] = root != nullptr;
                    response["error"] = component->errorString();
                    if (root) {
                        QPointer<QQuickItem> previous = widget->rootObject();
                        widget->setContent(widget->source(), component, root);
                        if (previous) previous->deleteLater();
                    }
                    break;
                }
                QQmlComponent component(engine);
                component.setData("import QtQuick 2.12; import BillfishBookmarks 1.0; BookmarkPanel {}", QUrl("qrc:/BookmarksProbe.qml"));
                QObject *created = component.create();
                logLine(QString("QML TEST created=%1 errors=%2").arg(created != nullptr).arg(component.errorString()));
                if (created) created->deleteLater();
                break;
            }
            return;
        }
        if (action == "invoke") {
            const QString cls = command.value("class").toString();
            for (QObject *object : objects) {
                if (!cls.isEmpty() && cls != object->metaObject()->className()) continue;
                if (cls.isEmpty() && !command.contains("objectName")) continue;
                if (command.contains("objectName") && object->objectName() != command["objectName"].toString()) continue;
                if (command["activeVideo"].toBool()) {
                    auto *video = qobject_cast<QWidget *>(object->parent());
                    bool details = false;
                    for (QObject *parent = object->parent(); parent; parent = parent->parent()) if (parent->inherits("PreviewDetailsWidget")) details = true;
                    if (!video || !video->isVisible() || !video->inherits("PreviewVideoWidget") || !details) continue;
                }
                const QByteArray method = command.value("method").toString().toLatin1();
                if (command.contains("property")) object->setProperty(command["property"].toString().toLatin1(), command["propertyValue"].toVariant());
                bool ok = false;
                if (command.contains("args")) {
                    auto args = command["args"].toArray();
                    QString first = args.size() > 0 ? args.at(0).toString() : QString();
                    QString second = args.size() > 1 ? args.at(1).toString() : QString();
                    if (args.size() == 1) ok = QMetaObject::invokeMethod(object, method, Qt::DirectConnection, Q_ARG(QString, first));
                    if (args.size() == 2) ok = QMetaObject::invokeMethod(object, method, Qt::DirectConnection, Q_ARG(QString, first), Q_ARG(QString, second));
                } else if (command.contains("value")) {
                    qlonglong value = qlonglong(command.value("value").toDouble());
                    ok = QMetaObject::invokeMethod(object, method, Qt::DirectConnection, Q_ARG(qlonglong, value));
                } else ok = QMetaObject::invokeMethod(object, method, Qt::DirectConnection);
                logLine(QString("INVOKE %1 %2 %3").arg(cls, method).arg(ok));
                response["ok"] = ok;
                if (ok) break;
            }
            return;
        }
        if (action == "quit") { qApp->quit(); return; }
        if (action == "snapshot") {
            QJsonArray bridges, players, overlays;
            for (QObject *object : objects) {
                if (object->objectName() == "BillfishBookmarksBridge") {
                    QJsonObject item;
                    for (const auto &name : {"ready", "position", "duration", "fileId", "storePath", "marks", "error"}) item[name] = QJsonValue::fromVariant(object->property(name));
                    bridges.append(item);
                }
                if (QByteArray(object->metaObject()->className()) == "sdk_player::SdkPlayer") {
                    auto *video = qobject_cast<QWidget *>(object->parent());
                    if (!video || !video->isVisible() || !video->inherits("PreviewVideoWidget")) continue;
                    qlonglong position = -1, duration = -1; int state = -1;
                    QMetaObject::invokeMethod(object, "getPositionMs", Q_RETURN_ARG(qlonglong, position));
                    QMetaObject::invokeMethod(object, "getDurationMs", Q_RETURN_ARG(qlonglong, duration));
                    QMetaObject::invokeMethod(object, "GetPlayerState", QGenericReturnArgument("SdkPlayer::State", &state));
                    players.append(QJsonObject{{"position", double(position)}, {"duration", double(duration)}, {"state", state}});
                }
                if (object->objectName() == "BillfishTimelineMarks") {
                    auto *widget = qobject_cast<QWidget *>(object);
                    overlays.append(QJsonObject{{"visible", widget->isVisible()}, {"width", widget->width()}, {"height", widget->height()}, {"maskRects", widget->mask().rectCount()}});
                }
            }
            response["bridges"] = bridges; response["players"] = players; response["overlays"] = overlays;
            return;
        }
        if (action == "capture") {
            for (QObject *object : objects) {
                auto *quick = qobject_cast<QQuickWidget *>(object);
                if (!quick || !quick->source().toString().contains("BfVideoFile.qml")) continue;
                response["saved"] = quick->grabFramebuffer().save(QDir::tempPath() + "/re/billfish/panel.png");
                break;
            }
            for (QWidget *widget : QApplication::allWidgets()) if (widget->objectName() == "PreviewControlWidget_m_pVideoSlider" && widget->isVisible()) {
                widget->grab().save(QDir::tempPath() + "/re/billfish/timeline.png"); break;
            }
            return;
        }
        for (QObject *object : objects) {
            const QString cls = object->metaObject()->className();
            if (cls.startsWith("Q") || cls.startsWith("BillfishBookmarks")) continue;
            QStringList methods;
            for (int i = 0; i < object->metaObject()->methodCount(); ++i) {
                const QString signature = object->metaObject()->method(i).methodSignature();
                if (signature.contains("File", Qt::CaseInsensitive) || signature.contains("Library") || signature.contains("path", Qt::CaseInsensitive) || signature.contains("Double")) methods << signature;
            }
            if (!methods.isEmpty()) logLine(QString("DETAIL %1 %2 %3").arg(quintptr(object), 0, 16).arg(cls, methods.join(";")));
            if (cls.contains("SdkPlayer")) {
                qlonglong position = -1, duration = -1;
                QMetaObject::invokeMethod(object, "getPositionMs", Q_RETURN_ARG(qlonglong, position));
                QMetaObject::invokeMethod(object, "getDurationMs", Q_RETURN_ARG(qlonglong, duration));
                logLine(QString("PLAYER %1 parent=%2 pos=%3 duration=%4").arg(quintptr(object), 0, 16).arg(object->parent()->metaObject()->className()).arg(position).arg(duration));
            }
        }
    }, Qt::QueuedConnection);
    return 0;
}

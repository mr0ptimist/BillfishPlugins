#define NOMINMAX
#include <windows.h>
#include <QtWidgets>
#include <QtQml>
#include <QQuickWidget>
#include <QQuickWindow>
#include <QQuickItem>

static QString clockText(qint64 ms)
{
    return QString("%1:%2.%3").arg(ms / 60000, 2, 10, QChar('0')).arg(ms / 1000 % 60, 2, 10, QChar('0')).arg(ms % 1000, 3, 10, QChar('0'));
}

static bool hostCompatible()
{
    static const bool result = [] {
        for (const auto &entry : QList<QPair<QString, QPair<qint64, QByteArray>>>{
                 {"preview.dll", {525312, "f55b8605198e81259ff8d3a2c033dfa8f597d5f97aa9af65be9163b0ceeb4c4d"}},
                 {"bfright.dll", {152576, "7ab906670210add930259659d52dc65c08b670b32bf3967bb1df5dd81da3677f"}}}) {
            QFile file(QCoreApplication::applicationDirPath() + "/ui_plugins/" + entry.first);
            if (!file.open(QIODevice::ReadOnly) || !file.seek(0x400)) return false;
            const auto data = file.read(entry.second.first);
            if (data.size() != entry.second.first || QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() != entry.second.second) return false;
        }
        return true;
    }();
    return result;
}

static qint64 selectedFileId(QObject *data)
{
    if (!data || !data->inherits("BfVideFileData") || !hostCompatible()) return 0;
    const auto module = GetModuleHandleW(L"bfright.dll");
    if (!module) return 0;
    using GetIds = int (*)(QObject *, QVector<qint64> *);
    QVector<qint64> ids;
    reinterpret_cast<GetIds>(reinterpret_cast<quintptr>(module) + 0xc700)(data, &ids); // 3.1.5.12 的只读素材查询，受代码段哈希约束。
    return ids.size() == 1 ? ids.first() : 0;
}

static qint64 previewFileId(QWidget *details)
{
    qint64 id = 0;
    if (details && details->inherits("PreviewDetailsWidget") && hostCompatible())
        memcpy(&id, reinterpret_cast<const char *>(details) + 0x70, sizeof(id)); // 与原程序素材切换信号的数据源一致。
    return id;
}

static qint64 playerNumber(QObject *player, const char *method)
{
    qlonglong value = 0;
    if (player) QMetaObject::invokeMethod(player, method, Qt::DirectConnection, Q_RETURN_ARG(qlonglong, value));
    return value;
}

static int playerState(QObject *player)
{
    int state = -1;
    if (player) QMetaObject::invokeMethod(player, "GetPlayerState", Qt::DirectConnection, QGenericReturnArgument("SdkPlayer::State", &state));
    return state;
}

struct Asset {
    QString name, size, md5;
    qint64 duration = 0;
};

static bool readAsset(const QString &library, qint64 id, Asset &asset)
{
    QLibrary sqlite(QCoreApplication::applicationDirPath() + "/sqlite3.dll");
    auto open = reinterpret_cast<int (*)(const char *, void **, int, const char *)>(sqlite.resolve("sqlite3_open_v2"));
    auto close = reinterpret_cast<int (*)(void *)>(sqlite.resolve("sqlite3_close"));
    auto prepare = reinterpret_cast<int (*)(void *, const char *, int, void **, const char **)>(sqlite.resolve("sqlite3_prepare_v2"));
    auto step = reinterpret_cast<int (*)(void *)>(sqlite.resolve("sqlite3_step"));
    auto text = reinterpret_cast<const unsigned char *(*)(void *, int)>(sqlite.resolve("sqlite3_column_text"));
    auto number = reinterpret_cast<qint64 (*)(void *, int)>(sqlite.resolve("sqlite3_column_int64"));
    auto finalize = reinterpret_cast<int (*)(void *)>(sqlite.resolve("sqlite3_finalize"));
    if (!open || !close || !prepare || !step || !text || !number || !finalize) return false;
    void *db = nullptr, *statement = nullptr;
    if (open((library + "/.bf/billfish.db").toUtf8().constData(), &db, 1, nullptr) != 0) {
        if (db) close(db);
        return false;
    }
    const QByteArray sql = QString("SELECT f.name,f.file_size,f.md5,v.duration FROM bf_file f JOIN bf_material_video v ON v.file_id=f.id WHERE f.id=%1").arg(id).toUtf8();
    bool ok = false;
    if (prepare(db, sql.constData(), -1, &statement, nullptr) == 0 && step(statement) == 100) {
        const auto name = text(statement, 0), md5 = text(statement, 2);
        asset.name = QString::fromUtf8(name ? reinterpret_cast<const char *>(name) : "");
        asset.size = QString::number(number(statement, 1));
        asset.md5 = QString::fromUtf8(md5 ? reinterpret_cast<const char *>(md5) : "");
        asset.duration = number(statement, 3);
        ok = !asset.name.isEmpty() && asset.duration > 0;
    }
    if (statement) finalize(statement);
    close(db);
    return ok;
}

class TimelineMarks : public QWidget
{
public:
    explicit TimelineMarks(QSlider *slider) : QWidget(slider), m_slider(slider)
    {
        setObjectName("BillfishTimelineMarks");
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        setCursor(Qt::PointingHandCursor);
        slider->installEventFilter(this);
    }
    void setMarks(const QVariantList &marks, qint64 duration)
    {
        m_marks = marks; m_duration = duration;
        updateGeometryAndMask();
    }
    std::function<void(QString)> activated;
protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::StyleChange) updateGeometryAndMask();
        return false;
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor("#ffce70"), 2));
        painter.setBrush(QColor("#ffce70"));
        for (const auto &mark : m_marks) {
            const int x = point(mark.toMap().value("timeMs").toLongLong());
            painter.drawLine(x, 5, x, height() - 2);
            painter.drawPolygon(QPolygon({QPoint(x - 4, 1), QPoint(x + 4, 1), QPoint(x, 7)}));
        }
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && activated) activated(closest(event->pos().x()).value("id").toString());
        event->accept();
    }
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::ToolTip) {
            auto *help = static_cast<QHelpEvent *>(event);
            const auto mark = closest(help->pos().x());
            QToolTip::showText(help->globalPos(), mark.value("timeText").toString() + "  " + mark.value("note").toString(), this);
            return true;
        }
        return QWidget::event(event);
    }
private:
    int point(qint64 ms) const
    {
        QStyleOptionSlider option;
        option.initFrom(m_slider);
        option.orientation = Qt::Horizontal;
        option.minimum = m_slider->minimum();
        option.maximum = m_slider->maximum();
        option.sliderPosition = m_slider->value();
        option.sliderValue = m_slider->value();
        option.upsideDown = m_slider->invertedAppearance() != (m_slider->layoutDirection() == Qt::RightToLeft);
        const QRect groove = m_slider->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, m_slider);
        const QRect handle = m_slider->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, m_slider);
        double fraction = m_duration > 0 ? qBound(0.0, double(ms) / m_duration, 1.0) : 0;
        if (option.upsideDown) fraction = 1 - fraction;
        return groove.left() + handle.width() / 2 + qRound(fraction * qMax(0, groove.width() - handle.width()));
    }
    QVariantMap closest(int x) const
    {
        QVariantMap result;
        int distance = INT_MAX;
        for (const auto &value : m_marks) {
            const auto mark = value.toMap();
            const int delta = qAbs(point(mark.value("timeMs").toLongLong()) - x);
            if (delta < distance) { result = mark; distance = delta; }
        }
        return result;
    }
    void updateGeometryAndMask()
    {
        setGeometry(m_slider->rect());
        QRegion region;
        for (const auto &value : m_marks) region += QRect(point(value.toMap().value("timeMs").toLongLong()) - 5, 0, 11, height());
        if (region.isEmpty()) { hide(); return; }
        setMask(region); show(); raise(); update();
    }
    QSlider *m_slider;
    QVariantList m_marks;
    qint64 m_duration = 0;
};

class BookmarkBridge : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *fileData READ fileData WRITE setFileData)
    Q_PROPERTY(bool ready READ ready NOTIFY contextChanged)
    Q_PROPERTY(QString positionText READ positionText NOTIFY positionChanged)
    Q_PROPERTY(qlonglong position READ position NOTIFY positionChanged)
    Q_PROPERTY(qlonglong duration READ duration NOTIFY contextChanged)
    Q_PROPERTY(QString fileId READ fileId NOTIFY contextChanged)
    Q_PROPERTY(QString storePath READ storePath NOTIFY contextChanged)
    Q_PROPERTY(QVariantList marks READ marks NOTIFY marksChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
public:
    explicit BookmarkBridge(QObject *parent = nullptr) : QObject(parent)
    {
        m_timer.setInterval(200);
        connect(&m_timer, &QTimer::timeout, this, &BookmarkBridge::refresh);
        m_timer.start();
    }
    ~BookmarkBridge() override { delete m_overlay; delete m_shortcut; }
    QObject *fileData() const { return m_fileData; }
    void setFileData(QObject *data) { m_fileData = data; QTimer::singleShot(0, this, &BookmarkBridge::refresh); }
    bool ready() const { return m_ready; }
    QString positionText() const { return clockText(m_position); }
    qlonglong position() const { return m_position; }
    qlonglong duration() const { return m_asset.duration; }
    QString fileId() const { return QString::number(m_id); }
    QString storePath() const { return m_library.isEmpty() ? QString() : m_library + "/.billfish-bookmarks.json"; }
    QVariantList marks() const { return m_marks; }
    QString error() const { return m_error; }
    Q_INVOKABLE int playbackState() const { return playerState(m_player); }
    Q_INVOKABLE void add(const QString &note)
    {
        refresh();
        if (!m_ready) return;
        const qint64 time = qBound<qint64>(0, playerNumber(m_player, "getPositionMs"), m_asset.duration);
        mutate([&](QJsonArray &marks) {
            for (const auto &mark : marks) if (qAbs(qint64(mark.toObject()["timeMs"].toDouble()) - time) < 100) { setError("附近已有收藏"); return false; }
            marks.append(QJsonObject{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"timeMs", double(time)}, {"note", note.trimmed().left(1000)}});
            return true;
        });
    }
    Q_INVOKABLE void renameMark(const QString &id, const QString &note)
    {
        refresh();
        mutate([&](QJsonArray &marks) {
            for (int i = 0; i < marks.size(); ++i) if (marks[i].toObject()["id"].toString() == id) {
                auto mark = marks[i].toObject(); mark["note"] = note.trimmed().left(1000); marks[i] = mark; return true;
            }
            return false;
        });
    }
    Q_INVOKABLE void removeMark(const QString &id)
    {
        refresh();
        mutate([&](QJsonArray &marks) {
            for (int i = 0; i < marks.size(); ++i) if (marks[i].toObject()["id"].toString() == id) { marks.removeAt(i); return true; }
            return false;
        });
    }
    Q_INVOKABLE void seekMark(const QString &id)
    {
        refresh();
        if (!m_ready) return;
        for (const auto &value : m_marks) {
            const auto mark = value.toMap();
            if (mark.value("id").toString() != id) continue;
            const qlonglong target = mark.value("timeMs").toLongLong();
            const int state = playerState(m_player);
            if (state != 1 && state != 2) { setError("播放器尚未准备好"); return; }
            if (!QMetaObject::invokeMethod(m_player, "setPosition", Qt::DirectConnection, Q_ARG(qlonglong, target))) setError("无法跳转到收藏位置");
            else setError({});
            return;
        }
    }
signals:
    void contextChanged();
    void positionChanged();
    void marksChanged();
    void errorChanged();
private:
    void setError(const QString &value) { if (m_error != value) { m_error = value; emit errorChanged(); } }
    bool loadDocument(QJsonObject &document)
    {
        QFile file(storePath());
        if (!file.exists()) { document = QJsonObject{{"version", 1}, {"videos", QJsonObject{}}}; return true; }
        if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024) { setError("无法读取收藏文件"); return false; }
        QJsonParseError parseError;
        const auto json = QJsonDocument::fromJson(file.readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !json.isObject() || json["version"].toInt() != 1 || !json["videos"].isObject()) {
            setError("收藏文件格式异常，已停止写入"); return false;
        }
        document = json.object();
        const auto videos = document["videos"].toObject();
        for (auto video = videos.begin(); video != videos.end(); ++video) {
            const auto item = video.value().toObject();
            if (!video.value().isObject() || !item["size"].isString() || !item["md5"].isString() || !item["duration"].isDouble() || !item["marks"].isArray()) {
                setError("收藏文件内容异常，已停止写入"); return false;
            }
            QSet<QString> ids;
            for (const auto &value : item["marks"].toArray()) {
                const auto mark = value.toObject();
                const QString id = mark["id"].toString();
                const double time = mark["timeMs"].toDouble(-1);
                if (id.isEmpty() || ids.contains(id) || !mark["timeMs"].isDouble() || time < 0 || time > item["duration"].toDouble() || time != qint64(time) || !mark["note"].isString()) {
                    setError("收藏记录异常，已停止写入"); return false;
                }
                ids.insert(id);
            }
        }
        return true;
    }
    bool sameAsset(const QJsonObject &video)
    {
        if (video.isEmpty()) return true;
        const bool same = video["size"].toString() == m_asset.size && qint64(video["duration"].toDouble()) == m_asset.duration &&
                          (m_asset.md5.isEmpty() || video["md5"].toString().isEmpty() || video["md5"].toString() == m_asset.md5);
        if (!same) setError("视频内容已变化，原收藏暂不应用");
        return same;
    }
    void updateMarks(const QJsonArray &array)
    {
        QVariantList marks;
        for (const auto &value : array) {
            auto map = value.toObject().toVariantMap();
            const qint64 time = map.value("timeMs").toLongLong();
            if (map.value("id").toString().isEmpty() || time < 0 || time > m_asset.duration) continue;
            map["timeText"] = clockText(time);
            marks << map;
        }
        std::sort(marks.begin(), marks.end(), [](const QVariant &a, const QVariant &b) { return a.toMap().value("timeMs").toLongLong() < b.toMap().value("timeMs").toLongLong(); });
        m_marks = marks;
        if (m_overlay) m_overlay->setMarks(m_marks, m_asset.duration);
        emit marksChanged();
    }
    void mutate(const std::function<bool(QJsonArray &)> &change)
    {
        if (m_id <= 0 || m_library.isEmpty() || !m_validAsset) return;
        Asset current;
        if (!readAsset(m_library, m_id, current) || current.size != m_asset.size || current.duration != m_asset.duration || current.md5 != m_asset.md5) { setError("素材已变化，请重新打开视频"); return; }
        QLockFile lock(storePath() + ".lock");
        if (!lock.tryLock(0)) { setError("收藏文件正忙，请稍后重试"); return; }
        QJsonObject document;
        if (!loadDocument(document)) return;
        auto videos = document["videos"].toObject();
        auto video = videos[fileId()].toObject();
        if (!sameAsset(video)) return;
        auto marks = video["marks"].toArray();
        if (!change(marks)) return;
        video = QJsonObject{{"size", m_asset.size}, {"md5", m_asset.md5}, {"duration", double(m_asset.duration)}, {"marks", marks}};
        videos[fileId()] = video;
        document["videos"] = videos;
        QSaveFile file(storePath());
        const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Indented);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) { setError("收藏保存失败，请检查目录权限"); return; }
        setError({});
        updateMarks(marks);
    }
    void refresh()
    {
        if (!m_fileData) return;
        const qint64 id = selectedFileId(m_fileData);
        QSettings settings(qEnvironmentVariable("APPDATA") + "/Billfish/config/recent_lib.ini", QSettings::IniFormat);
        settings.setIniCodec("UTF-8");
        const QString library = QDir::cleanPath(QDir::fromNativeSeparators(settings.value("LoadDefaultLibType/LastLoadLibPath").toString()));
        const QString name = m_fileData->property("name").toString();
        if (id != m_id || library != m_library || name != m_name) {
            m_id = id; m_library = library; m_name = name;
            m_validAsset = id > 0 && readAsset(library, id, m_asset) && (name == m_asset.name || name == QFileInfo(m_asset.name).completeBaseName());
            setError(m_validAsset ? QString() : "无法确认当前本地视频");
            QJsonObject document;
            if (m_validAsset && loadDocument(document)) {
                const auto video = document["videos"].toObject()[fileId()].toObject();
                if (sameAsset(video)) updateMarks(video["marks"].toArray());
                else { updateMarks({}); m_validAsset = false; }
            } else updateMarks({});
            emit contextChanged();
        }
        QObject *player = nullptr;
        QSlider *slider = nullptr;
        QWidget *details = nullptr;
        if (m_validAsset) for (QWidget *widget : QApplication::allWidgets()) {
            if (!widget->inherits("PreviewDetailsWidget") || !widget->isVisible() || previewFileId(widget) != m_id) continue;
            details = widget;
            for (QObject *candidate : widget->findChildren<QObject *>()) {
                if (QByteArray(candidate->metaObject()->className()) != "sdk_player::SdkPlayer") continue;
                auto *video = qobject_cast<QWidget *>(candidate->parent());
                if (!video || !video->inherits("PreviewVideoWidget") || !video->isVisible()) continue;
                const qint64 duration = playerNumber(candidate, "getDurationMs");
                if (qAbs(duration - m_asset.duration) > 250 || duration <= 0) continue;
                player = candidate;
                slider = video->findChild<QSlider *>("PreviewControlWidget_m_pVideoSlider");
                break;
            }
            break;
        }
        m_player = player;
        const bool ready = player && slider && (playerState(player) == 1 || playerState(player) == 2);
        if (m_ready != ready) { m_ready = ready; emit contextChanged(); }
        if (slider != m_slider) {
            delete m_overlay; m_overlay = nullptr; m_slider = slider;
            if (slider) {
                m_overlay = new TimelineMarks(slider);
                m_overlay->activated = [this](const QString &id) { seekMark(id); };
                m_overlay->setMarks(m_marks, m_asset.duration);
            }
        }
        if (details && !m_shortcut) {
            m_shortcut = new QShortcut(QKeySequence("Ctrl+B"), details->window());
            m_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
            connect(m_shortcut, &QShortcut::activated, this, [this] {
                QWidget *focus = QApplication::focusWidget();
                if (qobject_cast<QLineEdit *>(focus) || qobject_cast<QTextEdit *>(focus) || qobject_cast<QPlainTextEdit *>(focus)) return;
                if (auto *quick = qobject_cast<QQuickWidget *>(focus)) {
                    auto *item = quick->quickWindow()->activeFocusItem();
                    if (item && (item->inherits("QQuickTextInput") || item->inherits("QQuickTextEdit"))) return;
                }
                add({});
            });
        }
        const qint64 position = playerNumber(player, "getPositionMs");
        if (position != m_position) { m_position = position; emit positionChanged(); }
    }
    QPointer<QObject> m_fileData, m_player;
    QPointer<QSlider> m_slider;
    QPointer<TimelineMarks> m_overlay;
    QPointer<QShortcut> m_shortcut;
    QTimer m_timer;
    qint64 m_id = 0, m_position = 0;
    QString m_library, m_name, m_error;
    Asset m_asset;
    QVariantList m_marks;
    bool m_ready = false, m_validAsset = false;
};

class BookmarksPlugin : public QQmlExtensionPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)
public:
    void registerTypes(const char *uri) override { qmlRegisterType<BookmarkBridge>(uri, 1, 0, "BookmarkBridge"); }
};

#include "bookmarks.moc"

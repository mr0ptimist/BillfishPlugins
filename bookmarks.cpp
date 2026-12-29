#define NOMINMAX
#include <windows.h>
#include <cmath>
#include <memory>
#include <d3d11_4.h>
#include <dcomp.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <wrl.h>
#include <QtConcurrent/QtConcurrentRun>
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

static bool rotatePreview(QObject *player)
{
    auto *video = player ? qobject_cast<QWidget *>(player->parent()) : nullptr;
    const auto module = GetModuleHandleW(L"preview.dll");
    if (!video || QByteArray(video->metaObject()->className()) != "PreviewVideoWidget" || !module || !hostCompatible()) return false;
    auto *fields = reinterpret_cast<char *>(video);
    QObject *owner = nullptr;
    memcpy(&owner, fields + 0x48, sizeof(owner));
    if (owner != player) return false;
    float angle = 0;
    memcpy(&angle, fields + 0xb8, sizeof(angle)); // 3.1.5.12 打开视频时设置的方向，也是窗口适配使用的角度。
    if (!std::isfinite(angle)) return false;
    angle = std::fmod(angle + 90.f, 360.f);
    if (angle < 0) angle += 360.f;
    if (!QMetaObject::invokeMethod(player, "setAngle", Qt::DirectConnection, Q_ARG(float, angle))) return false;
    memcpy(fields + 0xb8, &angle, sizeof(angle));
    using FitVideo = void (*)(QWidget *, bool);
    reinterpret_cast<FitVideo>(reinterpret_cast<quintptr>(module) + 0x6a470)(video, true); // 启用宿主的适应窗口模式并居中。
    return true;
}

static bool editingText()
{
    QWidget *focus = QApplication::focusWidget();
    if (qobject_cast<QLineEdit *>(focus) || qobject_cast<QTextEdit *>(focus) || qobject_cast<QPlainTextEdit *>(focus)) return true;
    if (auto *quick = qobject_cast<QQuickWidget *>(focus)) {
        auto *item = quick->quickWindow()->activeFocusItem();
        return item && (item->inherits("QQuickTextInput") || item->inherits("QQuickTextEdit"));
    }
    return false;
}

static qint64 playerNumber(QObject *player, const char *method)
{
    qlonglong value = 0;
    if (player) QMetaObject::invokeMethod(player, method, Qt::DirectConnection, Q_RETURN_ARG(qlonglong, value));
    return value;
}

struct Asset {
    QString name, size, md5, source, format;
    qint64 duration = 0;
};

static QString currentLibrary()
{
    QSettings settings(qEnvironmentVariable("APPDATA") + "/Billfish/config/recent_lib.ini", QSettings::IniFormat);
    settings.setIniCodec("UTF-8");
    return QDir::cleanPath(QDir::fromNativeSeparators(settings.value("LoadDefaultLibType/LastLoadLibPath").toString()));
}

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
    const QByteArray sql = QString(
        "WITH RECURSIVE paths(pid,path,depth) AS ("
        " SELECT pid,name,0 FROM bf_file WHERE id=%1"
        " UNION ALL SELECT d.pid,d.name||'/'||p.path,p.depth+1 FROM paths p JOIN bf_folder d ON d.id=p.pid"
        " WHERE p.pid>0 AND p.depth<256)"
        " SELECT f.name,f.file_size,f.md5,v.duration,v.bf_extend,(SELECT path FROM paths WHERE pid=0)"
        " FROM bf_file f LEFT JOIN bf_material_video v ON v.file_id=f.id WHERE f.id=%1").arg(id).toUtf8();
    bool ok = false;
    if (prepare(db, sql.constData(), -1, &statement, nullptr) == 0 && step(statement) == 100) {
        const auto name = text(statement, 0), md5 = text(statement, 2);
        asset.name = QString::fromUtf8(name ? reinterpret_cast<const char *>(name) : "");
        asset.size = QString::number(number(statement, 1));
        asset.md5 = QString::fromUtf8(md5 ? reinterpret_cast<const char *>(md5) : "");
        asset.duration = number(statement, 3);
        const auto info = QJsonDocument::fromJson(reinterpret_cast<const char *>(text(statement, 4))).object();
        const auto media = QJsonDocument::fromJson(info["media_info_json_str"].toString().toUtf8());
        asset.format.clear();
        for (const QJsonValue track : media["media"]["track"].toArray()) {
            if (track["@type"].toString() != "Video") continue;
            asset.format = track["Format"].toString().toUpper();
            const QString codec = track["CodecID"].toString().toUpper();
            if (codec == "AV01" || codec == "V_AV1" || asset.format == "AV01") asset.format = "AV1";
            if (asset.format == "UNKNOWN") asset.format.clear();
            break;
        }
        const auto relative = QDir::fromNativeSeparators(QString::fromUtf8(reinterpret_cast<const char *>(text(statement, 5))));
        asset.source.clear();
        if (!relative.isEmpty() && QDir::isRelativePath(relative) && !relative.contains(':') && !relative.split('/').contains(".."))
            asset.source = QDir(library).filePath(relative);
        ok = !asset.name.isEmpty();
    }
    if (statement) finalize(statement);
    close(db);
    return ok;
}

using Microsoft::WRL::ComPtr;

class MediaRuntime
{
    HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
public:
    const bool ready = (SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE) && SUCCEEDED(MFStartup(MF_VERSION));
    ~MediaRuntime()
    {
        if (ready) MFShutdown();
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
};

static bool isAv1(const QString &source)
{
    MediaRuntime runtime;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    GUID codec{};
    const auto path = QDir::toNativeSeparators(source).toStdWString();
    return runtime.ready && SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader)) &&
           SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &type)) &&
           SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &codec)) && codec == MFVideoFormat_AV1;
}

class MediaNotify final : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IMFMediaEngineNotify>
{
public:
    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR param, DWORD) override
    {
        if (event == MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE) SetEvent(reinterpret_cast<HANDLE>(param));
        return S_OK;
    }
};

#include "av1surface.h"

class Av1Player : public QWidget
{
    Q_OBJECT
    MediaRuntime runtime;
    ComPtr<IMFMediaEngine> engine;
    ComPtr<IWICImagingFactory> imaging;
    ComPtr<IWICBitmap> bitmap;
    std::unique_ptr<Av1Surface> gpu;
    QString filePath;
    QTimer ticks;
    QElapsedTimer pendingFrame;
    bool frameReceived = false, renderError = false;
    QImage frame;
    QPointer<QWidget> preview, canvas, controls;
    QPointer<QObject> host;
    int angle = 0;
    int lastDuration = 0, lastState = 0;
    bool restoreCanvasUpdates = false;

    void syncCanvas()
    {
        if (!preview) return;
        const bool detached = canvas && canvas->isVisible() && canvas->window() != preview->window();
        QWidget *container = detached ? canvas->window() : preview.data();
        if (container == canvas && !container->updatesEnabled()) {
            container->setUpdatesEnabled(true); // 全屏时 MediaWidget 自身可能成为顶层窗口，默认禁止 Qt 重绘。
            restoreCanvasUpdates = true;
        }
        if (parentWidget() != container) setParent(container);
        if (restoreCanvasUpdates && canvas && container != canvas) {
            canvas->setUpdatesEnabled(false);
            restoreCanvasUpdates = false;
        }
        QRect bounds = container->rect();
        if (controls && container->isAncestorOf(controls) && controls->isVisibleTo(container)) {
            const int top = controls->mapTo(container, QPoint()).y();
            if (top > bounds.height() / 2) bounds.setBottom(top - 1);
        }
        if (geometry() != bounds) setGeometry(bounds);
        if (isHidden()) show();
        if (container->childAt(bounds.center()) != this) raise();
        if (gpu && !gpu->layout(HWND(winId()), angle)) fallback();
    }

    void requestFrame()
    {
        frameReceived = false;
        pendingFrame.restart();
        if (!ticks.isActive()) ticks.start(15);
    }

    void readFrame()
    {
        LONGLONG timestamp = 0;
        const bool available = engine->OnVideoStreamTick(&timestamp) == S_OK;
        if (available) frameReceived = true;
        if (paused() && ((!engine->IsSeeking() && frameReceived) || !pendingFrame.isValid() ||
                         pendingFrame.elapsed() > 1500)) ticks.stop();
        if (!available) return;
        DWORD w = 0, h = 0;
        if (FAILED(engine->GetNativeVideoSize(&w, &h)) || !w || !h || !width() || height() <= 0) return;
        if (gpu) {
            if (!gpu->present(engine.Get(), HWND(winId()), QSize(w, h), angle)) fallback();
            return;
        }
        QSize target = this->size();
        if (angle % 180) target.transpose();
        const QSize size = QSize(int(w), int(h)).scaled(target, Qt::KeepAspectRatio);
        if (size.isEmpty()) return;
        if (frame.size() != size || !bitmap) {
            bitmap.Reset();
            frame = QImage(size, QImage::Format_RGB32);
            if (frame.isNull() || FAILED(imaging->CreateBitmap(size.width(), size.height(), GUID_WICPixelFormat32bppBGRA,
                                                               WICBitmapCacheOnLoad, &bitmap))) return;
        }
        RECT dest{0, 0, size.width(), size.height()};
        MFVideoNormalizedRect src{0, 0, 1, 1};
        MFARGB black{0, 0, 0, 255};
        if (SUCCEEDED(engine->TransferVideoFrame(bitmap.Get(), &src, &dest, &black)) &&
            SUCCEEDED(bitmap->CopyPixels(nullptr, frame.bytesPerLine(), UINT(frame.sizeInBytes()), frame.bits()))) update();
    }

public:
    QPointer<QSlider> slider;
    Av1Player(QWidget *video, QWidget *media, QObject *player, QWidget *bar, QSlider *timeline)
        : QWidget(video), preview(video), canvas(media), controls(bar), host(player), slider(timeline)
    {
        setAttribute(Qt::WA_NativeWindow);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setMouseTracking(true);
        video->installEventFilter(this);
        if (canvas) canvas->installEventFilter(this);
    }
    ~Av1Player() override
    {
        ticks.stop();
        if (restoreCanvasUpdates && canvas) canvas->setUpdatesEnabled(false);
        if (engine) engine->Shutdown();
    }
private:
    bool openEngine(bool hardware)
    {
        ComPtr<IMFMediaEngineClassFactory> factory;
        ComPtr<IMFAttributes> options;
        auto notify = Microsoft::WRL::Make<MediaNotify>();
        if (!runtime.ready || !notify ||
            FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(MFCreateAttributes(&options, 3)) ||
            FAILED(options->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get())) ||
            FAILED(options->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM))) return false;
        if (hardware) {
            gpu = std::make_unique<Av1Surface>();
            if (!gpu->initialize(options.Get())) return false;
        } else {
            gpu.reset();
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&imaging)))) return false;
        }
        ComPtr<IMFMediaEngine> next;
        if (FAILED(factory->CreateInstance(0, options.Get(), &next))) return false;
        const auto nativePath = QDir::toNativeSeparators(filePath).toStdWString();
        BSTR source = SysAllocString(nativePath.c_str());
        if (!source) return false;
        const HRESULT result = next->SetSource(source);
        SysFreeString(source);
        if (FAILED(result)) { next->Shutdown(); return false; }
        engine = next;
        return true;
    }

    void fallback()
    {
        const auto old = engine;
        const double position = old->GetCurrentTime();
        const bool resume = !paused();
        if (!openEngine(false)) { ticks.stop(); renderError = true; return; }
        engine->SetVolume(old->GetVolume());
        engine->SetLoop(old->GetLoop());
        engine->SetPlaybackRate(old->GetPlaybackRate());
        old->Shutdown();
        if (position > 0) engine->SetCurrentTime(position);
        if (resume) engine->Play();
        requestFrame();
    }

public:
    bool start(const QString &path)
    {
        filePath = path;
        if (!openEngine(true) && !openEngine(false)) return false;
        if (FAILED(engine->Play())) {
            if (!gpu) return false;
            fallback();
            if (renderError || FAILED(engine->Play())) return false;
        }
        connect(&ticks, &QTimer::timeout, this, &Av1Player::readFrame);
        ticks.setTimerType(Qt::PreciseTimer);
        requestFrame();
        if (controls) {
            connect(controls, SIGNAL(signal_PlayPause()), this, SLOT(togglePlay()));
            connect(controls, SIGNAL(signal_seekPlay(int)), this, SLOT(seek(int)));
            connect(controls, SIGNAL(signal_setVolume(float)), this, SLOT(volume(float)));
            connect(controls, SIGNAL(signal_setReplay(bool)), this, SLOT(loop(bool)));
            connect(controls, SIGNAL(signal_speedChanged(float)), this, SLOT(speed(float)));
            connect(controls, SIGNAL(signal_forward()), this, SLOT(frameForward()));
            connect(controls, SIGNAL(signal_rewind()), this, SLOT(frameBackward()));
        }
        if (host) {
            double level = 1;
            bool muted = false;
            QMetaObject::invokeMethod(host, "GetVolume", Qt::DirectConnection, Q_RETURN_ARG(double, level));
            QMetaObject::invokeMethod(host, "GetMuted", Qt::DirectConnection, Q_RETURN_ARG(bool, muted));
            volume(muted ? 0 : float(level));
            QMetaObject::invokeMethod(host, "stop", Qt::DirectConnection);
        }
        syncCanvas();
        return true;
    }
    Q_INVOKABLE qlonglong getPositionMs() const { return qRound64(engine->GetCurrentTime() * 1000); }
    Q_INVOKABLE qlonglong getDurationMs() const
    {
        double seconds = engine->GetDuration();
        return std::isfinite(seconds) ? qRound64(seconds * 1000) : 0;
    }
    bool failed()
    {
        ComPtr<IMFMediaError> error;
        if (renderError) return true;
        if (FAILED(engine->GetError(&error)) || !error || error->GetErrorCode() == MF_MEDIA_ENGINE_ERR_NOERROR) return false;
        if (!gpu) return true;
        fallback();
        return renderError;
    }
    bool paused() const { return engine->IsPaused() || engine->IsEnded(); }
    Q_INVOKABLE void pause() { if (SUCCEEDED(engine->Pause())) ticks.stop(); }
    Q_INVOKABLE void play() { if (SUCCEEDED(engine->Play())) requestFrame(); }
    Q_INVOKABLE void setPosition(qlonglong ms) { if (SUCCEEDED(engine->SetCurrentTime(ms / 1000.0))) requestFrame(); }
    void step(bool forward)
    {
        if (!paused()) pause();
        ComPtr<IMFMediaEngineEx> extended;
        if (SUCCEEDED(engine.As(&extended)) && SUCCEEDED(extended->FrameStep(forward))) requestFrame();
    }
    void rotate() { angle = (angle + 90) % 360; syncCanvas(); update(); }
    void refreshControls()
    {
        syncCanvas();
        if (!controls || !slider) return;
        const auto duration = getDurationMs();
        if (duration <= 0 || duration > INT_MAX) return;
        if (lastDuration != duration || slider->maximum() != duration) {
            lastDuration = int(duration);
            QMetaObject::invokeMethod(controls, "slot_setVideoTotalTime", Qt::DirectConnection, Q_ARG(int, lastDuration));
        }
        if (!slider->isSliderDown())
            QMetaObject::invokeMethod(controls, "slot_updatePlayPos", Qt::DirectConnection, Q_ARG(int, int(getPositionMs())));
        const int state = paused() ? 2 : 1;
        if (host && lastState != state) {
            lastState = state;
            QMetaObject::invokeMethod(host, "stateChanged", Qt::DirectConnection, Q_ARG(int, state));
        }
    }

public slots:
    void frameBackward() { step(false); }
    void frameForward() { step(true); }
    void seek(int ms) { setPosition(ms); }
    void volume(float value) { engine->SetVolume(qBound(0.0, double(value), 1.0)); }
    void speed(float value) { if (value > 0) engine->SetPlaybackRate(value); }
    void loop(bool enabled) { engine->SetLoop(enabled); }
    void togglePlay()
    {
        if (engine->IsEnded()) { setPosition(0); play(); }
        else if (paused()) play();
        else pause();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == preview || watched == canvas) {
            const auto type = event->type();
            if (type == QEvent::Resize || type == QEvent::Show || type == QEvent::ParentChange || type == QEvent::ZOrderChange)
                QTimer::singleShot(0, this, &Av1Player::syncCanvas);
        }
        return false;
    }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) togglePlay();
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::black);
        if (frame.isNull()) return;
        QSize area = this->size();
        painter.translate(area.width() / 2, area.height() / 2);
        painter.rotate(angle);
        if (angle % 180) area.transpose();
        const QSize size = frame.size().scaled(area, Qt::KeepAspectRatio);
        painter.drawImage(QRect(QPoint(-size.width()/2, -size.height()/2), size), frame);
    }
};

static int playerState(QObject *player)
{
    if (auto *av1 = qobject_cast<Av1Player *>(player)) return av1->paused() ? 2 : 1;
    int state = -1;
    if (player) QMetaObject::invokeMethod(player, "GetPlayerState", Qt::DirectConnection, QGenericReturnArgument("SdkPlayer::State", &state));
    return state;
}

class TimelineMarks : public QWidget
{
    Q_OBJECT
public:
    TimelineMarks(QSlider *slider, QObject *player, std::function<bool()> currentVideo)
        : QWidget(slider), m_slider(slider), m_player(player), m_currentVideo(std::move(currentVideo))
    {
        setObjectName("BillfishTimelineMarks");
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        setCursor(Qt::PointingHandCursor);
        qApp->installEventFilter(this);
        m_seekTimer.setSingleShot(true);
        m_seekTimer.setInterval(33);
        connect(&m_seekTimer, &QTimer::timeout, this, [this] {
            if (m_dragging && m_previewTime != m_lastSeek) seek(m_previewTime);
        });
    }
    ~TimelineMarks() override
    {
        if (qApp) qApp->removeEventFilter(this);
        finishGesture(true);
    }
    void setMarks(const QVariantList &marks, qint64 duration)
    {
        finishGesture(true);
        m_marks = marks;
        if (m_duration != duration) { m_duration = m_span = duration; m_start = 0; }
        updateOverlay();
    }
    void setPosition(qint64 position)
    {
        if (position == m_position) return;
        m_position = position;
        if (zoomed()) update();
    }
signals:
    void activated(QString id);
    void moved(QString id, qint64 time);
protected:
    bool eventFilter(QObject *target, QEvent *event) override
    {
        if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)
            return handlePlaybackKey(qobject_cast<QWidget *>(target), static_cast<QKeyEvent *>(event));
        if (target != m_slider) return false;
        if (event->type() == QEvent::Wheel) {
            wheelEvent(static_cast<QWheelEvent *>(event));
            return event->isAccepted();
        }
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::StyleChange)
            updateGeometryAndMask();
        return false;
    }
    void wheelEvent(QWheelEvent *event) override
    {
        if (m_duration <= 0) { event->ignore(); return; }
        event->accept();
        if (m_pressed) return;
        const int delta = event->angleDelta().y();
        const double steps = delta ? delta / 120.0 : event->pixelDelta().y() / 60.0;
        if (!steps || !canSeek()) return;
        const qint64 span = qRound64(qBound(double(qMin<qint64>(60000, m_duration)),
                                            m_span * std::exp2(-steps), double(m_duration)));
        m_position = playerNumber(m_player, "getPositionMs");
        const qint64 offset = track().dx() < 0 ? span - span / 5 : span / 5;
        m_start = qBound<qint64>(0, m_position - offset, m_duration - span);
        m_span = span;
        updateOverlay();
        QToolTip::showText(event->globalPosition().toPoint(), clockText(m_start) + " – " + clockText(m_start + m_span), m_slider);
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (zoomed()) {
            painter.fillRect(rect(), QColor("#292929"));
            const auto axis = track();
            const int y = height() / 2;
            painter.setPen(QPen(QColor("#858585"), 3, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(axis.p1().x(), y, axis.p2().x(), y);
            const qint64 time = m_dragging ? m_previewTime : m_position;
            if (inView(time)) {
                const int x = point(time);
                painter.setPen(QPen(QColor("#80aeff"), 3));
                painter.drawLine(axis.p1().x(), y, x, y);
                painter.setBrush(Qt::white);
                painter.setPen(Qt::NoPen);
                painter.drawEllipse(QPoint(x,y), 4, 4);
            }
        }
        painter.setPen(QPen(QColor("#ffce70"), 2));
        painter.setBrush(QColor("#ffce70"));
        for (const auto &value : m_marks) {
            const qint64 time = markTime(value.toMap());
            if (!inView(time)) continue;
            const int x = point(time);
            painter.drawLine(x, 5, x, height() - 2);
            painter.drawPolygon(QPolygon({QPoint(x - 4, 1), QPoint(x + 4, 1), QPoint(x, 7)}));
        }
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || !canSeek()) return;
        m_pressX = event->pos().x();
        const auto mark = closest(m_pressX);
        m_pressedId = mark.value("id").toString();
        if (m_pressedId.isEmpty() && !zoomed()) return;
        m_pressed = true;
        m_pressTime = m_previewTime = m_pressedId.isEmpty() ? timeAt(m_pressX) : mark.value("timeMs").toLongLong();
        m_grabOffset = m_pressedId.isEmpty() ? 0 : m_pressX - point(m_pressTime);
        event->accept();
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (m_pressed && (event->buttons() & Qt::LeftButton)) updateDrag(event->pos().x());
    }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || !m_pressed) return;
        updateDrag(event->pos().x());
        if (!m_pressed) return;
        const QString id = m_pressedId;
        const qint64 time = m_previewTime;
        const bool dragged = m_dragging;
        finishGesture(false);
        updateGeometryAndMask();
        event->accept();
        if (!dragged && id.isEmpty()) seek(time);
        else if (!dragged) emit activated(id);
        else if (!id.isEmpty() && time != m_pressTime) emit moved(id, time);
    }
    bool event(QEvent *event) override
    {
        if ((event->type() == QEvent::UngrabMouse || event->type() == QEvent::Hide) && m_pressed) {
            finishGesture(true);
            updateGeometryAndMask();
        }
        if (event->type() == QEvent::ToolTip) {
            if (m_pressed) return true;
            auto *help = static_cast<QHelpEvent *>(event);
            const auto mark = closest(help->pos().x());
            const QString text = mark.isEmpty() ? clockText(timeAt(help->pos().x()))
                                                : mark.value("timeText").toString() + "  " + mark.value("note").toString();
            QToolTip::showText(help->globalPos(), text, this);
            return true;
        }
        return QWidget::event(event);
    }
private:
    bool handlePlaybackKey(QWidget *target, QKeyEvent *event)
    {
        if (!target || (event->modifiers() & ~Qt::KeypadModifier)) return false;
        const int key = event->key();
        const bool fullscreen = key == Qt::Key_Return || key == Qt::Key_Enter;
        auto *av1 = qobject_cast<Av1Player *>(m_player.data());
        const bool av1Key = av1 && key == Qt::Key_Space;
        if (!av1Key && !fullscreen && key != Qt::Key_D && key != Qt::Key_F) return false;
        if (!canSeek() || editingText() || QApplication::activePopupWidget() || QApplication::activeModalWidget()) return false;
        auto *video = qobject_cast<QWidget *>(m_player->parent());
        if (!video || !video->isVisible()) return false;
        QWidget *window = target->window();
        if (window != video->window() && window != m_slider->window()) {
            QWidget *parent = window->parentWidget();
            while (parent && parent != video) parent = parent->parentWidget();
            if (!parent) return false;
        }
        event->accept();
        if (event->type() != QEvent::KeyPress || m_pressed) return true;
        if (av1Key) {
            if (!event->isAutoRepeat()) av1->togglePlay();
        } else if (fullscreen) {
            if (event->isAutoRepeat()) return true;
            QWidget *controls = m_slider;
            while (!controls->inherits("PreviewControlWidget") && controls->parentWidget() && controls->parentWidget() != video) controls = controls->parentWidget();
            auto *button = controls->findChild<QAbstractButton *>("PreviewControlWidget_full_screen_btn");
            if (!button) button = controls->findChild<QAbstractButton *>("PreviewControlWidget_exit_full_screen_btn");
            if (button) button->click();
        } else {
            if (playerState(m_player) == 1) QMetaObject::invokeMethod(m_player, "pause", Qt::DirectConnection);
            if (canSeek()) QMetaObject::invokeMethod(m_player, key == Qt::Key_D ? "frameBackward" : "frameForward", Qt::DirectConnection);
        }
        return true;
    }
    bool zoomed() const { return m_span < m_duration; }
    bool inView(qint64 time) const { return time >= m_start && time <= m_start + m_span; }
    bool canSeek() const { return m_player && m_currentVideo(); }
    void seek(qlonglong time)
    {
        if (canSeek() && QMetaObject::invokeMethod(m_player, "setPosition", Qt::DirectConnection, Q_ARG(qlonglong, time))) {
            m_lastSeek = time;
            setPosition(time);
        }
    }
    void finishGesture(bool cancel)
    {
        m_seekTimer.stop();
        const bool dragged = m_dragging;
        m_dragging = m_pressed = false;
        m_pressedId.clear();
        if (!dragged) return;
        if (canSeek()) {
            if (cancel) seek(m_beforeDrag);
            else if (m_lastSeek != m_previewTime) seek(m_previewTime);
            if (m_resume) QMetaObject::invokeMethod(m_player, "play", Qt::DirectConnection);
        }
        QToolTip::hideText();
        setCursor(Qt::PointingHandCursor);
    }
    void updateDrag(int x)
    {
        if (!canSeek()) { finishGesture(true); return; }
        if (!m_dragging) {
            if (qAbs(x - m_pressX) < QApplication::startDragDistance()) return;
            const int state = playerState(m_player);
            if (state != 1 && state != 2) { finishGesture(true); return; }
            m_beforeDrag = playerNumber(m_player, "getPositionMs");
            m_resume = state == 1;
            if (m_resume && !QMetaObject::invokeMethod(m_player, "pause", Qt::DirectConnection)) { finishGesture(true); return; }
            m_dragging = true;
            m_lastSeek = -1;
            setCursor(Qt::ClosedHandCursor);
        }
        m_previewTime = x == m_pressX ? m_pressTime : timeAt(x - m_grabOffset);
        if (!m_seekTimer.isActive() && m_lastSeek != m_previewTime) {
            seek(m_previewTime);
            m_seekTimer.start();
        }
        updateGeometryAndMask();
        QToolTip::showText(mapToGlobal(QPoint(point(m_previewTime), 0)), clockText(m_previewTime), this);
    }
    qint64 markTime(const QVariantMap &mark) const
    {
        return m_dragging && mark.value("id").toString() == m_pressedId ? m_previewTime : mark.value("timeMs").toLongLong();
    }
    QLine track() const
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
        const int left = groove.left() + handle.width() / 2;
        const int right = left + qMax(0, groove.width() - handle.width());
        return option.upsideDown ? QLine(right, 0, left, 0) : QLine(left, 0, right, 0);
    }
    int point(qint64 time) const
    {
        const auto axis = track();
        return axis.x1() + (m_span ? qRound(double(time - m_start) / m_span * axis.dx()) : 0);
    }
    double fractionAt(int x) const
    {
        const auto axis = track();
        return axis.dx() ? qBound(0.0, double(x - axis.x1()) / axis.dx(), 1.0) : 0;
    }
    qint64 timeAt(int x) const { return m_start + qRound64(fractionAt(x) * m_span); }
    QVariantMap closest(int x) const
    {
        QVariantMap result;
        int distance = 6;
        for (const auto &value : m_marks) {
            const auto mark = value.toMap();
            const auto time = markTime(mark);
            if (!inView(time)) continue;
            const int delta = qAbs(point(time) - x);
            if (delta < distance) { result = mark; distance = delta; }
        }
        return result;
    }
    void updateOverlay()
    {
        updateGeometryAndMask();
        setVisible(zoomed() || !m_marks.isEmpty());
        if (isVisible()) raise();
    }
    void updateGeometryAndMask()
    {
        setGeometry(m_slider->rect());
        if (zoomed()) clearMask();
        else {
            QRegion region;
            for (const auto &value : m_marks) region += QRect(point(markTime(value.toMap())) - 5, 0, 11, height());
            setMask(region);
        }
        update();
    }
    QSlider *m_slider;
    QVariantList m_marks;
    QPointer<QObject> m_player;
    std::function<bool()> m_currentVideo;
    QTimer m_seekTimer;
    qint64 m_duration = 0, m_start = 0, m_span = 0, m_position = 0;
    qint64 m_beforeDrag = 0, m_lastSeek = -1;
    QString m_pressedId;
    qint64 m_pressTime = 0, m_previewTime = 0;
    int m_pressX = 0, m_grabOffset = 0;
    bool m_pressed = false, m_dragging = false, m_resume = false;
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
    ~BookmarkBridge() override { delete m_overlay; delete m_av1; delete m_shortcut; delete m_rotateShortcut; }
    QObject *fileData() const { return m_fileData; }
    void setFileData(QObject *data) { m_fileData = data; QTimer::singleShot(0, this, &BookmarkBridge::refresh); }
    bool ready() const { return m_ready; }
    QString positionText() const { return clockText(m_position); }
    qlonglong position() const { return m_position; }
    qlonglong duration() const { return m_av1 && !m_asset.duration ? m_av1->getDurationMs() : m_asset.duration; }
    QString fileId() const { return QString::number(m_id); }
    QString storePath() const { return m_library.isEmpty() ? QString() : m_library + "/.billfish-bookmarks.json"; }
    QVariantList marks() const { return m_marks; }
    QString error() const { return m_previewMessage.isEmpty() ? m_error : m_previewMessage; }
    Q_INVOKABLE int playbackState() const { return playerState(m_player); }
    Q_INVOKABLE void add(const QString &note)
    {
        refresh();
        if (!m_ready) return;
        if (duration() <= 0) return;
        const qint64 time = qBound<qint64>(0, playerNumber(m_player, "getPositionMs"), duration());
        mutate([&](QJsonArray &marks) {
            if (!timeAvailable(marks, time, {})) return false;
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
    bool timeAvailable(const QJsonArray &marks, qint64 time, const QString &exceptId)
    {
        for (const auto &value : marks) {
            const auto mark = value.toObject();
            if (mark["id"].toString() != exceptId && qAbs(qint64(mark["timeMs"].toDouble()) - time) < 100) {
                setError("附近已有收藏"); return false;
            }
        }
        return true;
    }
    void moveMark(const QString &id, qint64 time)
    {
        const auto library = m_library;
        const auto file = m_id;
        refresh();
        if (!m_fileData || !m_ready || m_id != file || m_library != library || time < 0 || time > duration()) return;
        mutate([&](QJsonArray &marks) {
            if (!timeAvailable(marks, time, id)) return false;
            for (int i = 0; i < marks.size(); ++i) {
                auto mark = marks[i].toObject();
                if (mark["id"].toString() != id) continue;
                mark["timeMs"] = double(time);
                marks[i] = mark;
                return true;
            }
            return false;
        });
    }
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
        const bool same = video["size"].toString() == m_asset.size && qint64(video["duration"].toDouble()) == duration() &&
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
            if (map.value("id").toString().isEmpty() || time < 0 || time > duration()) continue;
            map["timeText"] = clockText(time);
            marks << map;
        }
        std::sort(marks.begin(), marks.end(), [](const QVariant &a, const QVariant &b) { return a.toMap().value("timeMs").toLongLong() < b.toMap().value("timeMs").toLongLong(); });
        m_marks = marks;
        if (m_overlay) m_overlay->setMarks(m_marks, duration());
        emit marksChanged();
    }
    void mutate(const std::function<bool(QJsonArray &)> &change)
    {
        if (m_id <= 0 || m_library.isEmpty() || !m_validAsset || duration() <= 0) return;
        Asset current;
        const bool found = readAsset(m_library, m_id, current);
        const bool analyzed = m_av1 && !m_asset.duration && current.format == "AV1" &&
                              current.source == m_asset.source && current.duration == duration();
        if (!found || current.size != m_asset.size || current.md5 != m_asset.md5 ||
            (current.duration != m_asset.duration && !analyzed)) {
            setError("素材已变化，请重新打开视频");
            return;
        }
        QLockFile lock(storePath() + ".lock");
        if (!lock.tryLock(0)) { setError("收藏文件正忙，请稍后重试"); return; }
        QJsonObject document;
        if (!loadDocument(document)) return;
        auto videos = document["videos"].toObject();
        auto video = videos[fileId()].toObject();
        if (!sameAsset(video)) return;
        auto marks = video["marks"].toArray();
        if (!change(marks)) return;
        video = QJsonObject{{"size", m_asset.size}, {"md5", m_asset.md5}, {"duration", double(duration())}, {"marks", marks}};
        videos[fileId()] = video;
        document["videos"] = videos;
        QSaveFile file(storePath());
        const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Indented);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) { setError("收藏保存失败，请检查目录权限"); return; }
        setError({});
        updateMarks(marks);
    }
    void resetPreview()
    {
        m_probe = {};
        if (m_av1) delete m_overlay;
        delete m_av1;
        m_video.clear();
        m_checked = false;
        m_probePending = false;
        if (!m_previewMessage.isEmpty()) { m_previewMessage.clear(); emit errorChanged(); }
    }
    void openAv1(QWidget *video, QObject *host)
    {
        if (video != m_video || (!video && m_checked) ||
            (m_av1 && !m_av1->slider && video && video->inherits("PreviewVideoWidget") && video->findChild<QSlider *>("PreviewControlWidget_m_pVideoSlider")))
            resetPreview();
        m_video = video;
        if (!video || !m_validAsset || m_checked) return;
        if (m_asset.format.isEmpty()) {
            if (m_asset.source.isEmpty()) return;
            if (!m_probePending) {
                m_probe = QtConcurrent::run(isAv1, m_asset.source);
                m_probePending = true;
                return;
            }
            if (!m_probe.isFinished()) return;
            m_probePending = false;
            m_asset.format = m_probe.result() ? "AV1" : "OTHER";
            emit contextChanged();
        }
        if (m_asset.format != "AV1") return;
        m_checked = true;
        const QFileInfo file(m_asset.source);
        if (!file.isFile() || file.size() != m_asset.size.toLongLong()) {
            m_previewMessage = "无法定位 AV1 原片，请检查本地库路径";
        } else {
            auto *timeline = video->inherits("PreviewVideoWidget")
                ? video->findChild<QSlider *>("PreviewControlWidget_m_pVideoSlider") : nullptr;
            QWidget *bar = timeline;
            while (bar && !bar->inherits("PreviewControlWidget")) bar = bar->parentWidget();
            QWidget *canvas = nullptr;
            for (auto *child : video->findChildren<QWidget *>()) {
                if (child->inherits("MediaWidget") && video->inherits("PreviewVideoWidget")) { canvas = child; break; } // 原生全屏会同时移动画布和控制条。
            }
            m_av1 = new Av1Player(video, canvas, host, bar, timeline);
            if (!m_av1->start(m_asset.source)) {
                delete m_av1;
                m_previewMessage = "无法启动 Windows 媒体引擎，请检查系统媒体组件";
            }
        }
        emit errorChanged();
    }
    void refresh()
    {
        if (!m_fileData) { resetPreview(); return; }
        const qint64 id = selectedFileId(m_fileData);
        const QString library = currentLibrary();
        const QString name = m_fileData->property("name").toString();
        const bool changedVideo = id != m_id || library != m_library || name != m_name;
        if (changedVideo) {
            resetPreview();
            m_id = id; m_library = library; m_name = name;
            m_validAsset = id > 0 && readAsset(library, id, m_asset) && (name == m_asset.name || name == QFileInfo(m_asset.name).completeBaseName());
            setError(m_validAsset ? QString() : "无法确认当前本地视频");
            QJsonObject document;
            if (m_validAsset && m_asset.duration > 0 && loadDocument(document)) {
                const auto video = document["videos"].toObject()[fileId()].toObject();
                if (sameAsset(video)) updateMarks(video["marks"].toArray());
                else { updateMarks({}); m_validAsset = false; }
            } else updateMarks({});
            emit contextChanged();
        }
        QObject *player = nullptr, *previewPlayer = nullptr;
        QSlider *slider = nullptr;
        QWidget *details = nullptr, *surface = nullptr;
        if (m_validAsset) for (QWidget *widget : QApplication::allWidgets()) {
            if (!widget->inherits("PreviewDetailsWidget") || !widget->isVisible() || previewFileId(widget) != m_id) continue;
            details = widget;
            for (QObject *candidate : widget->findChildren<QObject *>()) {
                if (QByteArray(candidate->metaObject()->className()) != "sdk_player::SdkPlayer") continue;
                auto *video = qobject_cast<QWidget *>(candidate->parent());
                if (!video || !video->inherits("PreviewVideoWidget") || !video->isVisible()) continue;
                surface = video;
                previewPlayer = candidate;
                const qint64 duration = playerNumber(candidate, "getDurationMs");
                if (m_asset.duration <= 0 || qAbs(duration - m_asset.duration) > 250 || duration <= 0) continue;
                player = candidate;
                slider = video->findChild<QSlider *>("PreviewControlWidget_m_pVideoSlider");
                if (!slider && player == m_player && !changedVideo) slider = m_slider; // 全屏时宿主把控制条移到独立窗口。
                break;
            }
            break;
        }
        if (!surface && details) {
            for (auto *widget : details->findChildren<QWidget *>()) {
                if (widget->inherits("PreviewVideoWidget") && widget->isVisible()) { surface = widget; break; }
            }
        }
        if (!surface && details && (!m_asset.duration || m_asset.format == "AV1")) surface = details;
        openAv1(surface, previewPlayer);
        if (m_av1 && m_av1->failed()) {
            delete m_overlay;
            delete m_av1;
            m_previewMessage = "Windows 无法播放此原片，请检查 AV1 视频扩展及文件格式";
            emit errorChanged();
        }
        if (m_av1) {
            player = m_av1;
            slider = m_av1->slider;
            m_av1->refreshControls();
        }
        const bool changedPlayer = m_player != player;
        m_player = player;
        const bool ready = player && slider && (!m_av1 || m_av1->getDurationMs() > 0) && (playerState(player) == 1 || playerState(player) == 2);
        if (m_ready != ready) {
            m_ready = ready;
            if (ready && m_av1 && !m_asset.duration) {
                QJsonObject document;
                if (loadDocument(document)) {
                    const auto video = document["videos"].toObject()[fileId()].toObject();
                    updateMarks(sameAsset(video) ? video["marks"].toArray() : QJsonArray{});
                }
            }
            if (ready && m_av1 && m_overlay && !changedVideo && !changedPlayer) m_overlay->setMarks(m_marks, duration());
            emit contextChanged();
        }
        if (slider != m_slider || changedPlayer || changedVideo) {
            delete m_overlay; m_overlay = nullptr; m_slider = slider;
            if (slider) {
                QPointer<QWidget> preview = details;
                m_overlay = new TimelineMarks(slider, player, [this, preview, id, library] {
                    return m_fileData && m_library == library && preview && previewFileId(preview) == id && selectedFileId(m_fileData) == id;
                });
                connect(m_overlay, &TimelineMarks::activated, this, &BookmarkBridge::seekMark);
                connect(m_overlay, &TimelineMarks::moved, this, &BookmarkBridge::moveMark);
                m_overlay->setMarks(m_marks, duration());
            }
        }
        QWidget *shortcutWindow = m_av1 ? m_av1->window() : (details ? details->window() : nullptr);
        if (m_rotateShortcut && m_rotateShortcut->parent() != shortcutWindow) delete m_rotateShortcut;
        if (ready && !m_rotateShortcut) {
            m_rotateShortcut = new QShortcut(QKeySequence("Alt+K"), shortcutWindow);
            m_rotateShortcut->setAutoRepeat(false);
            connect(m_rotateShortcut, &QShortcut::activated, this, [this] {
                if (!m_fileData || editingText()) return;
                refresh();
                if (m_av1) m_av1->rotate();
                else if (m_ready && !rotatePreview(m_player)) setError("无法旋转当前视频");
            });
        }
        if (m_rotateShortcut) m_rotateShortcut->setEnabled(ready);
        if (m_shortcut && m_shortcut->parent() != shortcutWindow) delete m_shortcut;
        if (shortcutWindow && !m_shortcut) {
            m_shortcut = new QShortcut(QKeySequence("Ctrl+B"), shortcutWindow);
            m_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
            connect(m_shortcut, &QShortcut::activated, this, [this] {
                if (!editingText()) add({});
            });
        }
        const qint64 position = playerNumber(player, "getPositionMs");
        if (m_overlay) m_overlay->setPosition(position);
        if (position != m_position) { m_position = position; emit positionChanged(); }
    }
    QPointer<QObject> m_fileData, m_player;
    QPointer<QSlider> m_slider;
    QPointer<TimelineMarks> m_overlay;
    QPointer<QShortcut> m_shortcut, m_rotateShortcut;
    QTimer m_timer;
    QPointer<Av1Player> m_av1;
    QPointer<QWidget> m_video;
    QFuture<bool> m_probe;
    bool m_checked = false, m_probePending = false;
    QString m_previewMessage;
    qint64 m_id = 0, m_position = 0;
    QString m_library, m_name, m_error;
    Asset m_asset;
    QVariantList m_marks;
    bool m_ready = false, m_validAsset = false;
};

class IFileInfo;

class Av1Refresh : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    QPointer<QObject> table;
    QHash<qint64, QByteArray> pending;
    QString library;
public slots:
    void filesModified(const QVector<QSharedPointer<const IFileInfo>> &files);
};

#include "av1import.h"

class BookmarksPlugin : public QQmlExtensionPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)
public:
    void registerTypes(const char *uri) override
    {
        qmlRegisterType<BookmarkBridge>(uri, 1, 0, "BookmarkBridge");
        if (hostCompatible()) QMetaObject::invokeMethod(this, [this] { startAv1Imports(this); }, Qt::QueuedConnection);
    }
};

#include "bookmarks.moc"

#pragma once

struct Av1Frame {
    QImage image;
    qint64 duration = 0;
};

static bool av1Dark(const QImage &frame)
{
    const auto grid = frame.scaled(32, 18, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    int lit = 0;
    for (int y = 0; y < grid.height(); ++y)
        for (int x = 0; x < grid.width(); ++x)
            if (qGray(grid.pixel(x, y)) > 24) ++lit;
    return lit <= grid.width() * grid.height() / 50;
}

static Av1Frame decodeAv1(const QString &path)
{
    ComPtr<IMFAttributes> attrs;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> native, rgb;
    GUID codec{};
    UINT32 w = 0, h = 0;
    const auto file = QDir::toNativeSeparators(path).toStdWString();
    constexpr DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    if (FAILED(MFCreateAttributes(&attrs, 1)) ||
        FAILED(attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) ||
        FAILED(MFCreateSourceReaderFromURL(file.c_str(), attrs.Get(), &reader)) ||
        FAILED(reader->GetNativeMediaType(video, 0, &native)) ||
        FAILED(native->GetGUID(MF_MT_SUBTYPE, &codec)) || codec != MFVideoFormat_AV1 ||
        FAILED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
        FAILED(reader->SetStreamSelection(video, TRUE)) ||
        FAILED(MFCreateMediaType(&rgb)) ||
        FAILED(rgb->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(rgb->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) ||
        FAILED(reader->SetCurrentMediaType(video, nullptr, rgb.Get()))) return {};
    rgb.Reset();
    if (FAILED(reader->GetCurrentMediaType(video, &rgb)) ||
        FAILED(MFGetAttributeSize(rgb.Get(), MF_MT_FRAME_SIZE, &w, &h)) ||
        !w || !h || quint64(w) * h > 40000000) return {};
    PROPVARIANT length{};
    if (FAILED(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &length))) return {};
    const qint64 ms = length.vt == VT_UI8 ? qRound64(length.uhVal.QuadPart / 10000.0) : 0;
    PropVariantClear(&length);
    if (ms <= 0) return {};
    QImage first;
    const qint64 targets[] = {qMin<qint64>(ms / 10, 3000), ms / 2, ms * 4 / 5};
    int target = 0;
    PROPVARIANT pos{};
    pos.vt = VT_I8;
    pos.hVal.QuadPart = targets[target] * 10000;
    reader->SetCurrentPosition(GUID_NULL, pos);
    for (int i = 0; i < 64; ++i) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample(video, 0, nullptr, &flags, nullptr, &sample)) ||
            (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED))) break;
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMF2DBuffer> plane;
        BYTE *data = nullptr;
        LONG stride = 0;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) break;
        const bool usePlane = SUCCEEDED(buffer.As(&plane));
        if (usePlane) {
            if (FAILED(plane->Lock2D(&data, &stride))) break;
        } else {
            DWORD bytes = 0;
            stride = LONG(MFGetAttributeUINT32(rgb.Get(), MF_MT_DEFAULT_STRIDE, UINT32(-LONG(w * 4))));
            if (FAILED(buffer->Lock(&data, nullptr, &bytes))) break;
            if (qAbs(qint64(stride)) * h > bytes) { buffer->Unlock(); break; }
            if (stride < 0) data -= qint64(h - 1) * stride;
        }
        QImage frame(w,h,QImage::Format_RGB32);
        if (!frame.isNull() && qAbs(qint64(stride)) >= 4*w) {
            for (UINT y = 0; y < h; ++y) memcpy(frame.scanLine(y), data + qint64(y)*stride, 4*w);
        } else frame = {};
        if (usePlane) plane->Unlock2D();
        else buffer->Unlock();
        if (frame.isNull()) break;
        if (first.isNull()) first = frame;
        if (!av1Dark(frame)) return {frame, ms};
        if (++target >= int(std::size(targets))) break;
        pos.hVal.QuadPart = targets[target] * 10000;
        if (FAILED(reader->SetCurrentPosition(GUID_NULL, pos))) break;
    }
    return {first, ms};
}
static QByteArray av1Preview(const QImage &frame, int shortEdge)
{
    QImage image = frame;
    if (qMin(frame.width(), frame.height()) > shortEdge) {
        image = frame.scaled(shortEdge, shortEdge, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "WEBP", 90) || QImage::fromData(bytes, "WEBP").size() != image.size()) return {};
    return bytes;
}

static QByteArray av1FileUpdate(qint64 id, int width, int height, qint64 duration)
{
    auto number = [](quint64 value) {
        QByteArray bytes;
        while (value >= 128) {
            bytes.append(char((value & 127) | 128));
            value >>= 7;
        }
        bytes.append(char(value));
        return bytes;
    };
    auto integer = [&](int field, qint64 value) { return number(field << 3) + number(value); };
    auto message = [&](int field, const QByteArray &value) { return number((field << 3) | 2) + number(value.size()) + value; };
    const auto video = integer(2, id) + integer(3, duration) + integer(4, 0); // BFVideo
    const auto file = integer(1, id) + integer(20, 1) + integer(21, 60) + integer(22, 60) +
                      integer(23, width) + integer(24, height) + message(41, video) + integer(46, 1);
    return message(9, file); // DataCenterResponse.bf_file_updates，未提供的字段保留原值。
}

static void publishAv1Update(const QString &library, const QByteArray &update, qint64 watchId = 0)
{
    if (!qobject_cast<QApplication *>(QCoreApplication::instance()) || currentLibrary() != library) return;
    static const auto center = []() -> quintptr {
        for (const auto &entry : QList<QPair<QString, QByteArray>>{
                 {"datacenter.dll", "c3086ed8efce3d2dc11a482b2798eaa1b5f171970b05a681015bece4d5b27f09"},
                 {"datamodel.dll", "4d47008537fd72ccbe63f84c87b1b822f661e1f83186d56acbae37cf3af3d244"}}) {
            QFile dll(QCoreApplication::applicationDirPath() + "/ui_plugins/" + entry.first);
            if (!dll.open(QIODevice::ReadOnly) || QCryptographicHash::hash(dll.readAll(), QCryptographicHash::Sha256).toHex() != entry.second) return 0;
        }
        return reinterpret_cast<quintptr>(GetModuleHandleW(L"datacenter.dll"));
    }();
    if (!center) return;
    auto field = [](const void *object, int offset) {
        quintptr result = 0;
        memcpy(&result, static_cast<const char *>(object) + offset, sizeof(result));
        return result;
    };
    QObject *queue = nullptr;
    QList<QObject *> roots{qApp};
    for (auto *window : QApplication::topLevelWidgets()) roots.append(window);
    for (auto *root : roots) {
        for (auto *model : root->findChildren<QObject *>()) {
            if (!model->inherits("BFDataModelBase")) continue;
            auto *manager = reinterpret_cast<QObject *>(field(model, 0x20)); // 3.1.5.12，模型订阅分析信号的 IDataCenterManager。
            if (!manager || field(manager, 0) != center + 0x139100 || manager->thread() != qApp->thread()) continue;
            auto *candidate = reinterpret_cast<QObject *>(field(manager, 0x50));
            if (!candidate || field(candidate, 0) != center + 0x1397b0 || !field(candidate, 0x30)) continue;
            if (queue && queue != candidate) return;
            queue = candidate;
        }
    }
    if (!queue) return;
    if (watchId) {
        auto *source = reinterpret_cast<QObject *>(field(queue, 0x10));
        auto *table = source ? reinterpret_cast<QObject *>(field(source, 0x20)) : nullptr;
        if (table && field(table, 0) == center + 0x13f3b0) {
            static QPointer<Av1Refresh> listener;
            if (!listener || listener->library != library || listener->table != table) {
                if (listener) listener->deleteLater();
                listener = new Av1Refresh(qApp);
                listener->library = library;
                listener->table = table;
                QObject::connect(table, SIGNAL(signalFilesModified(QVector<QSharedPointer<const IFileInfo>>)),
                                 listener, SLOT(filesModified(QVector<QSharedPointer<const IFileInfo>>)), Qt::QueuedConnection);
            }
            listener->pending.insert(watchId, update);
            QTimer::singleShot(15000, listener, [target = listener.data(), watchId, update] {
                if (target->pending.value(watchId).constData() == update.constData()) target->pending.remove(watchId);
            });
        }
    }
    using FileChange = void (*)(QObject *, int, const char *, size_t);
    reinterpret_cast<FileChange>(center + 0x1f7e0)(queue, 8, update.constData(), size_t(update.size())); // 入队时同步复制消息，宿主线程更新模型和视图。
}

void Av1Refresh::filesModified(const QVector<QSharedPointer<const IFileInfo>> &files)
{
    if (pending.isEmpty() || sender() != table) return;
    for (const auto &file : files) {
        if (!file) continue;
        const auto *data = reinterpret_cast<const char *>(file.data());
        qint64 id;
        int status;
        memcpy(&id, data + 8, sizeof(id));
        memcpy(&status, data + 0x32, sizeof(status));
        if (status != 2 || !pending.contains(id)) continue;
        publishAv1Update(library, pending.take(id)); // 内置分析器可能在补分析完成后才批量发出失败通知。
    }
}

class Av1Catalog
{
    using Callback = int (*)(void *, int, char **, char **);
    mutable QLibrary sqlite{QCoreApplication::applicationDirPath() + "/sqlite3.dll"};
    void *db = nullptr;
    const QString root;
    const QString from =
        " FROM bf_file f JOIN bf_material_v2 m ON m.file_id=f.id "
        " JOIN bf_type t ON t.tid=f.tid AND t.name IN ('mp4','mkv','webm')"
        " WHERE f.is_link=0 AND f.is_hide=0 AND m.status=2 AND m.is_recycle=0"
        " AND m.w=0 AND m.h=0 AND m.thumb_tid=0 AND m.image_tid=0"
        " AND EXISTS (SELECT 1 FROM library WHERE version=41)"
        " AND EXISTS (SELECT 1 FROM bf_type WHERE tid=60 AND name='webp')";
    using Exec = int (*)(void *, const char *, Callback, void *, char **);
    bool run(const QString &sql, Callback callback = nullptr, void *context = nullptr) const
    {
        auto exec = reinterpret_cast<Exec>(sqlite.resolve("sqlite3_exec"));
        return db && exec && !exec(db, sql.toUtf8().constData(), callback, context, nullptr);
    }

    bool matches(qint64 id, const QFileInfo &source) const
    {
        bool found = false;
        return run("SELECT 1" + from + QString(" AND f.id=%1 AND f.file_size=%2 AND f.mtime=%3")
                   .arg(id).arg(source.size()).arg(source.lastModified().toSecsSinceEpoch()),
                   [](void *result, int, char **, char **) { *static_cast<bool *>(result) = true; return 0; }, &found) && found;
    }

public:
    explicit Av1Catalog(const QString &library) : root(QFileInfo(library).canonicalFilePath())
    {
        auto open = reinterpret_cast<int (*)(const char *, void **, int, const char *)>(sqlite.resolve("sqlite3_open_v2"));
        const QString path = root + "/.bf/billfish.db";
        if (root.isEmpty() || QFileInfo(path).canonicalFilePath() != path || !open) return;
        if (open(path.toUtf8().constData(), &db, 2, nullptr)) close();
        else run("PRAGMA trusted_schema=OFF; PRAGMA busy_timeout=2000");
    }
    Q_DISABLE_COPY(Av1Catalog)
    ~Av1Catalog() { close(); }
    void close()
    {
        auto release = reinterpret_cast<int (*)(void *)>(sqlite.resolve("sqlite3_close"));
        if (db && release) release(db);
        db = nullptr;
    }
    QList<qint64> pending(qint64 since) const
    {
        QList<qint64> ids;
        run("SELECT f.id" + from + " AND NOT EXISTS (SELECT 1 FROM bf_material_video WHERE file_id=f.id)" + QString(" AND f.born >= %1").arg(since),
            [](void *out, int, char **values, char **) {
                static_cast<QList<qint64> *>(out)->append(QByteArray(values[0]).toLongLong());
                return 0;
            }, &ids);
        return ids;
    }
    bool repair(qint64 id, const QString &expectedPath = {}, QDeadlineTimer deadline = QDeadlineTimer(0))
    {
        Asset asset;
        if (id <= 0 || !db || !readAsset(root, id, asset) || asset.source.isEmpty()) return false;
        if (!expectedPath.isEmpty() && expectedPath != asset.source) return false;
        const QFileInfo file(asset.source);
        if (!file.isFile() || file.canonicalFilePath() != asset.source) return false;
        while (!matches(id, file)) { // OnEnd 早于宿主批量提交失败状态，等待期间不持有事务。
            if (deadline.hasExpired() || QCoreApplication::closingDown() || currentLibrary() != root) return false;
            QThread::msleep(200);
        }
        const auto frame = decodeAv1(asset.source);
        if (frame.image.isNull()) return false;
        const auto thumb = av1Preview(frame.image, 480), hd = av1Preview(frame.image, 900);
        if (thumb.isEmpty() || hd.isEmpty()) return false;
        const auto folder = root + "/.bf/.preview/" + QString("%1").arg(id % 256, 2, 16, QChar('0'));
        if (QFileInfo(root + "/.bf/.preview").canonicalFilePath() != root + "/.bf/.preview" ||
            !QDir().mkpath(folder) || QFileInfo(folder).canonicalFilePath() != folder) return false;
        const auto prefix = folder + "/" + QString::number(id);
        QFile thumbFile(prefix + ".small.webp"), hdFile(prefix + ".hd.webp");
        const int w = frame.image.width(), h = frame.image.height();
        QJsonObject track{{"@type","Video"},{"Format","AV1"},{"Width",QString::number(w)},{"Height",QString::number(h)}};
        QJsonObject media{{"media",QJsonObject{{"track",QJsonArray{track}}}}};
        QJsonObject info{{"media_info_json_str",QString::fromUtf8(QJsonDocument(media).toJson(QJsonDocument::Compact))}};
        const auto json = QJsonDocument(info).toJson(QJsonDocument::Compact).toHex();
        if (!run("BEGIN IMMEDIATE")) return false;
        Asset current;
        const QFileInfo now(asset.source);
        const bool valid = matches(id, now) && now.size() == file.size() && now.lastModified() == file.lastModified() &&
                           readAsset(root, id, current) && current.source == asset.source && current.md5 == asset.md5;
        const bool repeat = !expectedPath.isEmpty() && asset.duration == frame.duration && asset.format == "AV1";
        bool known = false;
        if (valid && repeat)
            run(QString("SELECT 1 FROM bf_material_video WHERE file_id=%1 AND duration=%2 AND rotation=0 AND bf_extend=CAST(X'%3' AS TEXT)")
                .arg(id).arg(frame.duration).arg(QString::fromLatin1(json)),
                [](void *result, int, char **, char **) { *static_cast<bool *>(result) = true; return 0; }, &known);
        auto save = [known, &frame](QFile &file, const QByteArray &bytes, bool &created) {
            if (known && file.exists()) {
                if (QFileInfo(file).canonicalFilePath() != file.fileName()) return false;
                const QImage existing(file.fileName(), "WEBP");
                if (existing.isNull()) return false;
                if (!av1Dark(existing) || av1Dark(frame.image)) return true;
                QSaveFile replacement(file.fileName());
                return replacement.open(QIODevice::WriteOnly) && replacement.write(bytes) == bytes.size() && replacement.commit();
            }
            created = file.open(QIODevice::WriteOnly | QIODevice::NewOnly);
            const bool ok = created && file.write(bytes) == bytes.size() && file.flush();
            file.close();
            return ok;
        };
        bool createdSmall = false, createdLarge = false;
        if (valid && (known || run(QString("INSERT OR ABORT INTO bf_material_video(file_id,duration,rotation,bf_extend)"
                                 " VALUES(%1,%2,0,CAST(X'%3' AS TEXT))").arg(id).arg(frame.duration).arg(QString::fromLatin1(json)))) &&
            save(thumbFile, thumb, createdSmall) && save(hdFile, hd, createdLarge) &&
            run(QString("UPDATE bf_material_v2 SET status=1,thumb_tid=60,image_tid=60,w=%1,h=%2 WHERE file_id=%3")
                .arg(w).arg(h).arg(id)) && run("COMMIT")) {
            const auto update = av1FileUpdate(id, w, h, frame.duration);
            QMetaObject::invokeMethod(qApp, [library = root, update, id] {
                publishAv1Update(library, update, id);
            }, Qt::QueuedConnection);
            return true;
        }
        run("ROLLBACK");
        if (createdLarge) hdFile.remove();
        if (createdSmall) thumbFile.remove();
        return false;
    }
};

class Av1Reanalysis
{
    const QString path = qEnvironmentVariable("APPDATA") + "/Billfish/Billfish_dev.log";
    qint64 offset = -1;
    bool requested = false, analyzing = false;
    QMap<qint64,QString> failures;

    static qint64 sessionOffset(QFile &log)
    {
        const auto end = log.size();
        FILETIME created, exited, kernel, user;
        if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return end;
        const quint64 ticks = (quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        const auto launch = QDateTime::fromSecsSinceEpoch(qint64(ticks / 10000000) - 11644473600LL);
        if (!log.seek(qMax<qint64>(0, end - 4 * 1024 * 1024))) return end;
        const auto tail = log.read(end - log.pos());
        const int start = tail.lastIndexOf("[MG=---------------- Start ----------------]");
        if (start < 0) return end;
        const int stamp = tail.lastIndexOf("[TM=", start);
        if (stamp < 0) return end;
        const auto time = QDateTime::fromString(QString::fromLatin1(tail.mid(stamp + 4, 24)).simplified(), Qt::TextDate);
        return time.isValid() && time >= launch ? log.pos() - tail.size() + start : end; // 只回看本次启动后、视频面板加载前的操作。
    }

    void process()
    {
        const auto size = QFileInfo(path).size();
        QFile log(path);
        if (!log.open(QIODevice::ReadOnly)) return;
        if (offset < 0 || size < offset) {
            requested = analyzing = false;
            failures.clear();
            offset = sessionOffset(log);
        }
        if (!log.seek(offset)) return;
        QMap<qint64,QString> completed;
        while (log.pos() < size) {
            const auto line = log.readLine();
            if (!line.endsWith('\n')) break;
            offset = log.pos();
            if (line.contains("[MG=Exec EditorCommand_AddAnalysis End! errCode=0]")) {
                requested = true;
            } else if (line.contains("[MG=CBFAnalyzeIntf::OnStart]")) {
                analyzing = requested;
                requested = false;
                failures.clear();
            } else if (line.contains("[MG=CBFAnalyzeIntf::OnEnd ")) {
                if (analyzing) completed.insert(failures);
                failures.clear();
                requested = analyzing = false;
            } else if (analyzing && line.contains("InnerParserContextReset Reset_Error,")) {
                static const QRegularExpression entry(R"(file_id = (\d+), .*file_path = (.+)\] \[BN=NULL\])");
                const auto match = entry.match(QString::fromUtf8(line));
                if (match.hasMatch()) failures.insert(match.captured(1).toLongLong(), QDir::fromNativeSeparators(match.captured(2)));
            }
        }
        if (completed.isEmpty()) return;
        const auto library = currentLibrary();
        if (!QDir::isAbsolutePath(library) || library.startsWith("//") || QFileInfo(library).canonicalFilePath() != library ||
            GetDriveTypeW(QDir::toNativeSeparators(library.left(3)).toStdWString().c_str()) != DRIVE_FIXED) return;
        MediaRuntime runtime;
        if (!runtime.ready) return;
        Av1Catalog db(library);
        const QDeadlineTimer deadline(6000);
        for (auto it = completed.cbegin(); it != completed.cend(); ++it) {
            if (QCoreApplication::closingDown() || currentLibrary() != library) break;
            if (it.value().startsWith(library + '/')) db.repair(it.key(), it.value(), deadline);
        }
    }

public:
    static void start(QObject *owner)
    {
        auto log = std::make_shared<Av1Reanalysis>();
        auto *timer = new QTimer(owner);
        auto *worker = new QFutureWatcher<void>(timer);
        QObject::connect(owner, &QObject::destroyed, worker, [worker] { worker->waitForFinished(); });
        QObject::connect(timer, &QTimer::timeout, timer, [log, worker] {
            if (worker->isRunning() || QFileInfo(log->path).size() == log->offset) return;
            worker->setFuture(QtConcurrent::run([log] { log->process(); }));
        });
        timer->start(1000);
    }
};

static void startAv1Imports(QObject *owner)
{
    Av1Reanalysis::start(owner);
    const auto config = qEnvironmentVariable("APPDATA") + "/BillfishBookmarks/av1-import.json";
    QFile file(config);
    if (!file.open(QIODevice::ReadOnly)) return;
    const auto settings = QJsonDocument::fromJson(file.readAll()).object();
    const auto library = settings["library"].toString();
    const auto since = qint64(settings["since"].toDouble());
    if (since <= 0 || !QDir::isAbsolutePath(library) || QFileInfo(library).canonicalFilePath() != library) return;
    const QString directory = library + "/.bf", database = directory + "/billfish.db";
    auto *timer = new QTimer(owner);
    timer->setSingleShot(true);
    auto *changes = new QFileSystemWatcher(timer);
    auto *watcher = new QFutureWatcher<QList<qint64>>(timer);
    auto schedule = [timer] { if (!timer->isActive()) timer->start(750); };
    QObject::connect(changes, &QFileSystemWatcher::fileChanged, timer, schedule);
    QObject::connect(changes, &QFileSystemWatcher::directoryChanged, timer, schedule);
    QObject::connect(owner, &QObject::destroyed, watcher, [watcher] { watcher->waitForFinished(); });
    QObject::connect(watcher, &QFutureWatcherBase::finished, timer, [=] {
        if (!watcher->result().isEmpty() && !timer->isActive()) timer->start(5000);
    });
    QObject::connect(timer, &QTimer::timeout, timer, [=, attempts = QHash<qint64,int>()]() mutable {
        if (watcher->isRunning()) { schedule(); return; }
        QFile current(config);
        if (!current.open(QIODevice::ReadOnly) || QJsonDocument::fromJson(current.readAll()).object() != settings) {
            timer->deleteLater();
            return;
        }
        if (!changes->directories().contains(directory)) changes->addPath(directory);
        for (const auto &path : {database, database + "-wal"}) {
            if (!changes->files().contains(path) && QFile::exists(path)) changes->addPath(path);
        }
        if (!changes->files().contains(database)) timer->start(30000);
        if (watcher->future().resultCount() > 0) {
            for (auto id : watcher->result()) ++attempts[id];
        }
        watcher->setFuture(QtConcurrent::run([library, since, attempts] {
            QList<qint64> tried;
            Av1Catalog db(library);
            const auto ids = db.pending(since);
            if (ids.isEmpty()) return tried;
            MediaRuntime runtime;
            if (!runtime.ready) return tried;
            for (auto id : ids) {
                if (attempts.value(id) >= 3) continue;
                db.repair(id);
                tried.append(id);
                if (tried.size() >= 4) break;
            }
            return tried;
        }));
    });
    schedule();
}

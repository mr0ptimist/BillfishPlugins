#pragma once

struct Av1Frame {
    QImage image;
    qint64 duration = 0;
};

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
    PROPVARIANT pos{};
    pos.vt = VT_I8;
    pos.hVal.QuadPart = qMin<qint64>(ms / 10, 3000) * 10000;
    reader->SetCurrentPosition(GUID_NULL, pos);
    for (int i = 0; i < 64; ++i) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample(video, 0, nullptr, &flags, nullptr, &sample)) ||
            (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED))) return {};
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMF2DBuffer> plane;
        BYTE *data = nullptr;
        LONG stride = 0;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) return {};
        const bool usePlane = SUCCEEDED(buffer.As(&plane));
        if (usePlane) {
            if (FAILED(plane->Lock2D(&data, &stride))) return {};
        } else {
            DWORD bytes = 0;
            stride = LONG(MFGetAttributeUINT32(rgb.Get(), MF_MT_DEFAULT_STRIDE, UINT32(-LONG(w * 4))));
            if (FAILED(buffer->Lock(&data, nullptr, &bytes))) return {};
            if (qAbs(qint64(stride)) * h > bytes) { buffer->Unlock(); return {}; }
            if (stride < 0) data -= qint64(h - 1) * stride;
        }
        QImage frame(w,h,QImage::Format_RGB32);
        if (!frame.isNull() && qAbs(qint64(stride)) >= 4*w) {
            for (UINT y = 0; y < h; ++y) memcpy(frame.scanLine(y), data + qint64(y)*stride, 4*w);
        } else frame = {};
        if (usePlane) plane->Unlock2D();
        else buffer->Unlock();
        return {frame, ms};
    }
    return {};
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
        " AND NOT EXISTS (SELECT 1 FROM bf_material_video WHERE file_id=f.id)"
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
        else run("PRAGMA trusted_schema=OFF");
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
        run("SELECT f.id" + from + QString(" AND f.born >= %1").arg(since),
            [](void *out, int, char **values, char **) {
                static_cast<QList<qint64> *>(out)->append(QByteArray(values[0]).toLongLong());
                return 0;
            }, &ids);
        return ids;
    }
    bool repair(qint64 id)
    {
        Asset asset;
        if (id <= 0 || !db || !readAsset(root, id, asset) || asset.source.isEmpty()) return false;
        const QFileInfo file(asset.source);
        if (!file.isFile() || file.canonicalFilePath() != asset.source || !matches(id, file)) return false;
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
        const bool createdSmall = valid && thumbFile.open(QIODevice::WriteOnly | QIODevice::NewOnly);
        const bool createdLarge = createdSmall && hdFile.open(QIODevice::WriteOnly | QIODevice::NewOnly);
        const bool saved = createdLarge && thumbFile.write(thumb) == thumb.size() && hdFile.write(hd) == hd.size() &&
                     thumbFile.flush() && hdFile.flush();
        thumbFile.close();
        hdFile.close();
        if (saved && run(QString("INSERT INTO bf_material_video(file_id,duration,rotation,bf_extend)"
                                 " VALUES(%1,%2,0,CAST(X'%3' AS TEXT))").arg(id).arg(frame.duration).arg(QString::fromLatin1(json))) &&
            run(QString("UPDATE bf_material_v2 SET status=1,thumb_tid=60,image_tid=60,w=%1,h=%2 WHERE file_id=%3")
                .arg(w).arg(h).arg(id)) && run("COMMIT")) return true;
        run("ROLLBACK");
        if (createdLarge) hdFile.remove();
        if (createdSmall) thumbFile.remove();
        return false;
    }
};

static void startAv1Imports(QObject *owner)
{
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

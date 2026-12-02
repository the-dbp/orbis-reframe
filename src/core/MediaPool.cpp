#include "MediaPool.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace media {

QString nextClipName(const QList<MediaClip> &clips)
{
    // Past the highest "video N" in use, so a deleted clip's name isn't
    // handed out again beside clips made after it.
    int highest = 0;
    static const QRegularExpression re(QStringLiteral("^video (\\d+)$"));
    for (const MediaClip &c : clips)
        if (const QRegularExpressionMatch m = re.match(c.name); m.hasMatch())
            highest = std::max(highest, m.captured(1).toInt());
    return QStringLiteral("video %1").arg(highest + 1);
}

const QStringList &extensions(MediaItem::Kind kind)
{
    // 360 clips: the master, not the .lrv / .LRF proxy; Insta360's photos,
    // of which an Interval series plays as a clip; and the GoPro MAX's .360.
    static const QStringList clip360 = {QStringLiteral("insv"), QStringLiteral("osv"),
                                        QStringLiteral("insp"), QStringLiteral("360")};
    static const QStringList video = {QStringLiteral("mp4"), QStringLiteral("mov"),
                                      QStringLiteral("mkv"), QStringLiteral("m4v"),
                                      QStringLiteral("webm"), QStringLiteral("avi")};
    static const QStringList audio = {QStringLiteral("mp3"),  QStringLiteral("wav"),
                                      QStringLiteral("flac"), QStringLiteral("aac"),
                                      QStringLiteral("m4a"),  QStringLiteral("ogg"),
                                      QStringLiteral("opus")};
    switch (kind) {
    case MediaItem::Kind::Clip360:
        return clip360;
    case MediaItem::Kind::Video:
        return video;
    case MediaItem::Kind::Audio:
        break;
    }
    return audio;
}

QString fileGlobs(const QStringList &exts)
{
    QStringList globs;
    for (const QString &ext : exts)
        globs << QStringLiteral("*.") + ext << QStringLiteral("*.") + ext.toUpper();
    return globs.join(QLatin1Char(' '));
}

std::optional<MediaItem::Kind> kindForPath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    for (const auto kind :
         {MediaItem::Kind::Clip360, MediaItem::Kind::Video, MediaItem::Kind::Audio})
        if (extensions(kind).contains(suffix))
            return kind;
    return std::nullopt;
}

QStringList filesInFolder(const QString &folder)
{
    QStringList out;
    const QDir dir(folder);
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name))
        if (kindForPath(fi.fileName()))
            out << fi.absoluteFilePath();
    return out;
}

bool isBackupAudio(const QString &path)
{
    const QFileInfo fi(path);
    QString stem = fi.completeBaseName();
    if (fi.suffix().compare(QStringLiteral("wav"), Qt::CaseInsensitive) != 0 ||
        !stem.endsWith(QStringLiteral("_backup"), Qt::CaseInsensitive))
        return false;
    stem.chop(QStringLiteral("_backup").size());
    const QDir dir = fi.absoluteDir();
    for (const auto kind : {MediaItem::Kind::Clip360, MediaItem::Kind::Video})
        for (const QString &ext : extensions(kind))
            if (dir.exists(stem + QLatin1Char('.') + ext))
                return true;
    return false;
}

QString firstMissingFile(const MediaItem &item)
{
    for (const QString &f : item.files())
        if (!QFileInfo::exists(f))
            return f;
    return QString();
}

void checkParts(MediaItem &item)
{
    for (MediaItem::Part &p : item.parts)
        p.missing = p.path != item.path && !QFileInfo::exists(p.path);
}

} // namespace media

QStringList MediaItem::partFiles() const
{
    QStringList out;
    for (const Part &p : parts)
        if (p.path != path)
            out << p.path;
    return out;
}

QList<highlight::Mark> MediaItem::shownMarks(const QList<qint64> &cameraMarks) const
{
    return highlight::shown(marks, hiddenMarks,
                            kind == Kind::Clip360 ? cameraMarks : QList<qint64>());
}

QList<SourceGap> MediaItem::gaps() const
{
    QList<SourceGap> out;
    qint64 end = 0; // where the part before ends
    for (const Part &p : parts) {
        if (p.startMs > end)
            out.append({end, p.startMs, QString()});
        if (p.missing)
            out.append({p.startMs, p.startMs + p.durationMs, p.path});
        end = std::max(end, p.startMs + p.durationMs);
    }
    return out;
}

MediaPool::MediaPool(QObject *parent) : QObject(parent) {}

int MediaPool::indexOf(const QString &path) const
{
    for (int i = 0; i < m_items.size(); ++i)
        if (m_items[i].path == path)
            return i;
    return -1;
}

const MediaItem *MediaPool::item(const QString &path) const
{
    const int i = indexOf(path);
    return i >= 0 ? &m_items[i] : nullptr;
}

bool MediaPool::add(MediaItem item)
{
    if (item.path.isEmpty() || contains(item.path))
        return false;
    item.missing = !media::firstMissingFile(item).isEmpty();
    media::checkParts(item);
    m_items.append(std::move(item));
    emit changed();
    return true;
}

void MediaPool::remove(const QStringList &paths)
{
    const auto removed = m_items.removeIf([&](const MediaItem &m) { return paths.contains(m.path); });
    const auto clips =
        m_clips.removeIf([&](const MediaClip &c) { return paths.contains(c.clip.sourcePath); });
    if (removed > 0 || clips > 0)
        emit changed();
}

bool MediaPool::relink(const QString &from, MediaItem item)
{
    const int i = indexOf(from);
    if (i < 0 || item.path.isEmpty())
        return false;
    const QString toPath = item.path; // `item` is moved into the list below
    if (item.path == from || contains(item.path)) {
        if (item.path != from) {
            MediaItem &to = m_items[indexOf(item.path)];
            to.marks = highlight::merged(to.marks, m_items[i].marks);
            to.hiddenMarks = highlight::merged(to.hiddenMarks, m_items[i].hiddenMarks);
            if (!to.settings)
                to.settings = m_items[i].settings;
            m_items.removeAt(i);
        } else { // the same clip file; its take's other files may have moved
            m_items[i].companions = item.companions;
            m_items[i].parts = item.parts;
            m_items[i].missing = !media::firstMissingFile(m_items[i]).isEmpty();
            media::checkParts(m_items[i]);
        }
    } else {
        item.missing = !media::firstMissingFile(item).isEmpty();
        media::checkParts(item);
        item.marks = m_items[i].marks;
        item.hiddenMarks = m_items[i].hiddenMarks;
        item.settings = m_items[i].settings;
        m_items[i] = std::move(item);
    }
    // Its clips are the file's where it is now.
    if (const MediaItem *to = this->item(toPath))
        for (MediaClip &c : m_clips)
            if (c.clip.sourcePath == from)
                fitClip(c.clip, *to);
    emit changed();
    return true;
}

void MediaPool::setSettings(const QString &path, const MediaItem::Settings &settings)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].kind != MediaItem::Kind::Clip360)
        return;
    MediaItem::Settings s = settings;
    s.color.clamp();
    if (m_items[i].settings == s)
        return;
    m_items[i].settings = s;
    emit changed();
}

namespace {

// A frame of the file: how near another a new mark may not be. A file
// whose rate isn't known takes 30 fps, as its preview plays it.
qint64 frameMs(const MediaItem &m)
{
    return std::max<qint64>(1, std::llround(1000.0 / (m.fps > 0.0 ? m.fps : 30.0)));
}

QList<qint64> cameraMarksOf(const MediaItem &m, const QList<qint64> &cameraMarks)
{
    return m.kind == MediaItem::Kind::Clip360 ? cameraMarks : QList<qint64>();
}

} // namespace

void MediaPool::addMark(const QString &path, qint64 sourceMs, const QList<qint64> &cameraMarks)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].kind == MediaItem::Kind::Audio)
        return;
    MediaItem &m = m_items[i];
    if (highlight::add(m.marks, m.hiddenMarks, sourceMs, m.durationMs, frameMs(m),
                       cameraMarksOf(m, cameraMarks)))
        emit changed();
}

void MediaPool::removeMarkNear(const QString &path, qint64 sourceMs,
                               const QList<qint64> &cameraMarks)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].kind == MediaItem::Kind::Audio)
        return;
    MediaItem &m = m_items[i];
    if (highlight::removeNear(m.marks, m.hiddenMarks, sourceMs, 0, m.durationMs,
                              cameraMarksOf(m, cameraMarks)))
        emit changed();
}

void MediaPool::removeMark(const QString &path, qint64 sourceMs)
{
    const int i = indexOf(path);
    if (i >= 0 && m_items[i].marks.removeOne(sourceMs))
        emit changed();
}

void MediaPool::setMarkHidden(const QString &path, qint64 sourceMs, bool hidden)
{
    const int i = indexOf(path);
    if (i >= 0 && m_items[i].kind == MediaItem::Kind::Clip360 &&
        highlight::setHidden(m_items[i].hiddenMarks, sourceMs, hidden))
        emit changed();
}

void MediaPool::showHiddenMarks(const QString &path)
{
    const int i = indexOf(path);
    if (i < 0 || m_items[i].hiddenMarks.isEmpty())
        return;
    m_items[i].hiddenMarks.clear();
    emit changed();
}

QStringList MediaPool::setMissing(const QHash<QString, bool> &missing)
{
    QStringList changed;
    for (MediaItem &m : m_items) {
        const auto it = missing.constFind(m.path);
        if (it != missing.cend() && m.missing != *it) {
            m.missing = *it;
            changed << m.path;
        }
        for (MediaItem::Part &p : m.parts) {
            const auto pit = missing.constFind(p.path);
            if (p.path != m.path && pit != missing.cend() && p.missing != *pit) {
                p.missing = *pit;
                if (!changed.contains(m.path))
                    changed << m.path;
            }
        }
    }
    if (!changed.isEmpty())
        emit missingChanged();
    return changed;
}

void MediaPool::setItems(const QList<MediaItem> &items, const QList<MediaClip> &clips)
{
    // Clips aren't compared (MediaClip has no ==): any is a change.
    if (items == m_items && clips.isEmpty() && m_clips.isEmpty())
        return;
    m_items = items;
    m_clips = clips;
    m_nextClipId = 1;
    for (const MediaClip &c : m_clips)
        m_nextClipId = std::max(m_nextClipId, c.id + 1);
    emit changed();
}

void MediaPool::fitClip(ClipItem &c, const MediaItem &m)
{
    c.sourcePath = m.path;
    c.sourceDurationMs = m.durationMs;
    c.fps = m.fps;
    c.sourceWidth = m.width;
    c.sourceHeight = m.height;
    c.flat = false;
    const qint64 len = std::max<qint64>(m.durationMs, ClipItem::kMinTrimMs);
    c.trimInMs = std::clamp<qint64>(c.trimInMs, 0, len - ClipItem::kMinTrimMs);
    c.trimOutMs = std::clamp<qint64>(c.trimOutMs, c.trimInMs + ClipItem::kMinTrimMs, len);
}

QList<MediaClip> MediaPool::clipsOf(const QString &path) const
{
    QList<MediaClip> out;
    for (const MediaClip &c : m_clips)
        if (c.clip.sourcePath == path)
            out << c;
    std::stable_sort(out.begin(), out.end(), [](const MediaClip &a, const MediaClip &b) {
        return a.clip.trimInMs != b.clip.trimInMs ? a.clip.trimInMs < b.clip.trimInMs
                                                  : a.clip.trimOutMs < b.clip.trimOutMs;
    });
    return out;
}

int MediaPool::clipCount(const QString &path) const
{
    return int(std::count_if(m_clips.begin(), m_clips.end(),
                             [&](const MediaClip &c) { return c.clip.sourcePath == path; }));
}

const MediaClip *MediaPool::clip(int id) const
{
    for (const MediaClip &c : m_clips)
        if (c.id == id)
            return &c;
    return nullptr;
}

int MediaPool::addClip(const QString &path, const ClipItem &edits, const QString &name)
{
    const MediaItem *m = item(path);
    if (!m || m->kind != MediaItem::Kind::Clip360)
        return 0;
    MediaClip c;
    c.id = m_nextClipId++;
    c.name = name.trimmed().isEmpty() ? media::nextClipName(m_clips) : name.trimmed();
    c.clip = edits;
    c.clip.id = 0;
    fitClip(c.clip, *m);
    m_clips << c;
    emit changed();
    return c.id;
}

void MediaPool::setClip(int id, const ClipItem &edits)
{
    for (MediaClip &c : m_clips) {
        if (c.id != id)
            continue;
        const MediaItem *m = item(c.clip.sourcePath);
        if (!m)
            return;
        c.clip = edits;
        c.clip.id = 0;
        fitClip(c.clip, *m);
        emit changed();
        return;
    }
}

void MediaPool::renameClip(int id, const QString &name)
{
    const QString n = name.trimmed();
    for (MediaClip &c : m_clips)
        if (c.id == id && !n.isEmpty() && c.name != n) {
            c.name = n;
            emit changed();
            return;
        }
}

int MediaPool::duplicateClip(int id)
{
    for (int i = 0; i < m_clips.size(); ++i) {
        if (m_clips[i].id != id)
            continue;
        MediaClip copy = m_clips[i];
        copy.id = m_nextClipId++;
        copy.name = QObject::tr("%1 copy").arg(m_clips[i].name);
        m_clips.insert(i + 1, copy);
        emit changed();
        return copy.id;
    }
    return 0;
}

void MediaPool::removeClip(int id)
{
    if (m_clips.removeIf([id](const MediaClip &c) { return c.id == id; }) > 0)
        emit changed();
}

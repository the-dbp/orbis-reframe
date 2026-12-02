#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

#include "ClipItem.h"
#include "HighlightMarks.h"
#include "SourceGap.h"

// One file in the project's media pool. The source's metadata is stored with
// the project (like a clip's) so a project opens without probing its media.
struct MediaItem {
    enum class Kind {
        Clip360, // an .insv: for the main video track
        Video,   // a flat video: for an overlay track
        Audio,   // an audio file: for an audio track
    };

    QString path; // absolute
    Kind kind = Kind::Clip360;
    qint64 durationMs = 0;
    int width = 0; // video only
    int height = 0;
    double fps = 0.0; // 0 = not known
    // The other files of a take that are part of this clip (absolute): a
    // ONE X2 clip's lens-1 file. `path` names the clip; it can't play
    // without these. Empty for a clip in one file.
    QStringList companions;
    // A recording the camera split over several files: every file in clip
    // order, `path`'s first, where each starts in the clip and how long it
    // is (camera::ClipMetadata::parts). Kept so that a part gone later is
    // known, and where. A part starting after the one before ends leaves a
    // gap: a part that wasn't there when the clip was added. Empty for a
    // clip in one file. Unlike a companion, a part that's gone leaves the
    // rest of the clip playing.
    struct Part {
        QString path; // absolute
        qint64 startMs = 0;
        qint64 durationMs = 0;
        bool missing = false; // as `missing`, for this file; not saved
        bool operator==(const Part &) const = default;
    };
    QList<Part> parts;
    // The file -- or for a take, one of its files -- wasn't found when the
    // item was added, the project loaded, or the files were last checked
    // (Project::recheckMissingMedia). Not saved.
    bool missing = false;
    // Highlight marks set on the file in the Media tab's preview, in the
    // file's source ms (a split recording's across its parts), as a clip
    // keeps them (ClipItem::marks / hiddenMarks): the user's own, and the
    // camera's the user hid. A clip made from the file starts with a copy
    // of them; editing them later leaves clips already made as they are. A
    // flat video has only its own; an audio file none.
    QList<qint64> marks;
    QList<qint64> hiddenMarks;
    // A 360 video's own settings, set in the Media tab's preview: what the
    // preview shows it with, and what a clip made from it starts with (a
    // copy: editing them later leaves clips already made as they are).
    // Unset until first edited -- and in a project from before them: the
    // preview and a new clip then take what a clip at the timeline's end
    // would (Timeline::newClip).
    struct Settings {
        orbiscore::StabConfig stabilization;
        ColorGrade color;
        bool operator==(const Settings &) const = default;
    };
    std::optional<Settings> settings;

    // `path`, then the companions.
    QStringList files() const { return QStringList{path} + companions; }
    // The later parts' files.
    QStringList partFiles() const;
    // The source spans no file plays: the parts that are missing, and the
    // gaps between parts, in source order.
    QList<SourceGap> gaps() const;
    // The marks the file shows, sorted: its own and those of the file's
    // `cameraMarks` it doesn't hide (a flat video's are ignored: it has
    // none).
    QList<highlight::Mark> shownMarks(const QList<qint64> &cameraMarks) const;

    bool operator==(const MediaItem &o) const
    {
        return path == o.path && kind == o.kind && durationMs == o.durationMs &&
               width == o.width && height == o.height && fps == o.fps &&
               companions == o.companions && parts == o.parts && missing == o.missing &&
               marks == o.marks && hiddenMarks == o.hiddenMarks && settings == o.settings;
    }
};

// A clip cut from a 360 video in its preview (clip mode): a clip as the
// timeline has them, kept in the project beside the timeline, with a name of
// its own. `clip` holds its edits: in and out, reframe keys and panes,
// stabilization, colour, effects, privacy blur, marks; its sourcePath is the
// video's. What is kept per file -- the stitch settings and the measurements
// (sync fine-tune, seam correction, lens colour) -- isn't: a clip takes them
// from its file, as its timeline clips do. Any number from one video,
// overlapping or not; a clip is in the project from the moment it's made.
struct MediaClip {
    int id = 0; // unique in the project, kept in its file
    QString name;
    ClipItem clip;
};

namespace media {

// What a drag of clips (MediaClip) out of the Media tab carries: their ids,
// comma-separated. The timeline takes it like a clip file.
inline constexpr char kClipMimeType[] = "application/x-orbis-reframe-media-clips";

// "video 1", "video 2", ...: the first such name no clip in `clips` has.
QString nextClipName(const QList<MediaClip> &clips);

// What a file is by its extension: .insv, a flat video (mp4, mov, ...) or an
// audio file (mp3, wav, ...). Nothing for anything else, the .lrv proxy
// included. The timeline's file drops and the pool's imports use the same
// lists.
std::optional<MediaItem::Kind> kindForPath(const QString &path);

// The extensions of one kind, lower case, no dot.
const QStringList &extensions(MediaItem::Kind kind);

// A file dialog's patterns for `exts` (lower case, no dot): each in lower and
// upper case, "*.mp4 *.MP4 ...". The dialog's matching is case-sensitive on
// Linux, and cameras name their files in capitals (DJI's .OSV, .MP4).
QString fileGlobs(const QStringList &exts);

// The files of a folder (not its subfolders) that kindForPath() knows, sorted
// by name.
QStringList filesInFolder(const QString &folder);

// A camera's backup sound recording: an X6 writes "<clip stem>_backup.wav"
// beside each clip, the same take's sound uncompressed (docs/formats/
// insta360-x6.md). True for such a wav whose clip is beside it; one's own
// "song_backup.wav" without a video of that name isn't one.
bool isBackupAudio(const QString &path);

// The first of `item`'s files that isn't on the disk, empty when all are.
// Its parts aren't asked: a missing one leaves the rest playing.
QString firstMissingFile(const MediaItem &item);

// Marks each of `item`'s parts missing or not by whether its file is on the disk.
void checkParts(MediaItem &item);

} // namespace media

// The project's media: every file imported into it, plus every file used on
// the timeline (Project adds those). Files are referenced where they are, not
// copied. Order is the order they were added; the Media tab sorts for display.
class MediaPool : public QObject {
    Q_OBJECT

public:
    explicit MediaPool(QObject *parent = nullptr);

    const QList<MediaItem> &items() const { return m_items; }
    int count() const { return int(m_items.size()); }
    bool contains(const QString &path) const { return indexOf(path) >= 0; }
    int indexOf(const QString &path) const;
    // Null if `path` isn't in the pool.
    const MediaItem *item(const QString &path) const;

    // Add `item` (its `missing` is set from the disk here). False, and
    // nothing changes, if its path is already in the pool.
    bool add(MediaItem item);
    // Remove these paths, and their clips; the ones not in the pool are
    // ignored.
    void remove(const QStringList &paths);
    // The file at `from` is `item` now (found again after a move or rename):
    // it takes `from`'s place in the list, or `from` just goes when `item`'s
    // path is in the pool already. `missing` is set from the disk; the
    // highlight marks go with the file (into the item already there, with
    // its own). False if `from` isn't in the pool.
    bool relink(const QString &from, MediaItem item);
    // Set `missing` from `missing` (path -> missing) for the items it names,
    // and each part's for the parts it names. Emits missingChanged(), not
    // changed(): a file coming and going isn't an edit. Returns the items'
    // paths that changed (an item whose part changed among them).
    QStringList setMissing(const QHash<QString, bool> &missing);
    // The highlight marks of the file at `path` (MediaItem::marks), as the
    // timeline edits a clip's (Timeline::addClipMark and the rest), over
    // the whole file; `cameraMarks` are the file's. Refused on an audio
    // file, and the hiding on a flat video. Each emits changed() when it
    // changed something.
    void addMark(const QString &path, qint64 sourceMs, const QList<qint64> &cameraMarks);
    void removeMarkNear(const QString &path, qint64 sourceMs, const QList<qint64> &cameraMarks);
    void removeMark(const QString &path, qint64 sourceMs);
    void setMarkHidden(const QString &path, qint64 sourceMs, bool hidden);
    void showHiddenMarks(const QString &path);
    // A 360 video's own settings (MediaItem::settings); the grade is
    // clamped as a clip's. Refused on a flat video or an audio file. Emits
    // changed() when they changed.
    void setSettings(const QString &path, const MediaItem::Settings &settings);
    // The clips cut from its videos (MediaClip), in the order they were made.
    const QList<MediaClip> &clips() const { return m_clips; }
    // Those of the video at `path`, by their in, then their out.
    QList<MediaClip> clipsOf(const QString &path) const;
    int clipCount(const QString &path) const;
    // Null if no clip has `id`.
    const MediaClip *clip(int id) const;
    // A new clip of the 360 video at `path` with `edits` (sourcePath, the
    // file's facts and an in and out inside the file set here), named
    // `name` or the next "video N". Returns its id; 0, and nothing changes,
    // for a file not in the pool or not a 360 video.
    int addClip(const QString &path, const ClipItem &edits, const QString &name = QString());
    // Its edits replaced by `edits`' (its id, name and file stay; the in
    // and out are kept inside the file, ClipItem::kMinTrimMs apart).
    // Emits changed() always: edits aren't compared (the project's undo
    // drops a step that changed nothing).
    void setClip(int id, const ClipItem &edits);
    void renameClip(int id, const QString &name);
    // A copy named "<name> copy" after it; its id.
    int duplicateClip(int id);
    void removeClip(int id);

    // Replace everything (a project load / undo). Emits changed() once.
    void setItems(const QList<MediaItem> &items, const QList<MediaClip> &clips = {});
    void clear() { setItems({}); }

signals:
    // Anything in the pool changed.
    void changed();
    // Only items' `missing` changed (setMissing).
    void missingChanged();

private:
    // `c` as a clip of `m`: its file and facts, the in and out inside it.
    static void fitClip(ClipItem &c, const MediaItem &m);

    QList<MediaItem> m_items;
    QList<MediaClip> m_clips;
    int m_nextClipId = 1;
};

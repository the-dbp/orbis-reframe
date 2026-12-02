// MainWindow's preview of a file from the Media tab: the file plays in the
// viewport in the timeline's place, with its own sound, so takes can be
// watched and looked around in before they go on the timeline. Playback
// keeps the timeline meanwhile (PlaybackController / AudioPlayer
// showSource) and shows it again, where it was, when the preview ends.

#include "MainWindow.h"

#include <QApplication>
#include <QFileInfo>

#include <algorithm>
#include <cmath>

#include "AudioPlayer.h"
#include "ClipFactsCache.h"
#include "ClipModeWidget.h"
#include "InsetFeed.h"
#include "MediaPoolPanel.h"
#include "PlaybackController.h"
#include "PlayerBar.h"
#include "StabilizerCache.h"
#include "RenderJobs.h"
#include "TimelineWidget.h"
#include "panels/MediaInfoPanel.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

namespace {

// A flat video's or an audio file's stand-in picture rate when the file
// doesn't say (the length is what matters: the picture is a layer, or none).
constexpr double kDefaultSourceFps = 30.0;

} // namespace

void MainWindow::previewMedia(const QString &path)
{
    if (path.isEmpty())
        return;
    if (path == m_sourcePath) {
        QMetaObject::invokeMethod(m_controller, "togglePlay", Qt::QueuedConnection);
        return;
    }
    if (showSource(path))
        QMetaObject::invokeMethod(m_controller, "play", Qt::QueuedConnection);
}

bool MainWindow::showSource(const QString &path)
{
    const MediaItem *m = m_project->mediaPool()->item(path);
    if (!m || m->missing || m->durationMs <= 0)
        return false;
    // A box being drawn is for the timeline's picture.
    if (m_trackSelecting)
        setTrackSelecting(false);
    if (m_plateSelecting)
        setPlateSelecting(false);

    // The file as it would play on a timeline of its own: its sound (and a
    // flat video's picture, a full-frame layer) from that timeline, the way
    // the main timeline's are made.
    Timeline own;
    PlaybackController::Segment seg;
    seg.sourcePath = path;
    seg.outMs = m->durationMs;
    seg.sourceDurationMs = m->durationMs;
    seg.fps = m->fps > 0.0 ? m->fps : kDefaultSourceFps;
    std::vector<InsetFeed::Clip> insets;
    QList<qint64> marks;
    std::optional<ClipItem> clip;
    std::optional<ClipItem> videoClip; // without its own settings: clip mode's
    switch (m->kind) {
    case MediaItem::Kind::Clip360: {
        // Stitched as it would be if it went on at the end of the timeline:
        // with its other clips' stitch settings when it's there already, and
        // the lens guard its file's profiles allow -- read now if they
        // aren't in yet, as the timeline reads them when a file goes on.
        const ClipFileFacts facts = m_clipFacts->factsNow(path);
        const stitch::LensGuardProfiles &guards = facts.lensGuards;
        // Its stabilization too, until it has its own: the nearest 360
        // clip's, as it would be there (Off with none).
        ClipItem c = m_timeline->newClip(m_timeline->count(), path, m->durationMs, m->fps,
                                         m->width, m->height, false, guards);
        c.id = PlaybackController::kSourceClipId;
        videoClip = c;
        // The file's own settings once it has them.
        if (m->settings) {
            c.stabilization = m->settings->stabilization;
            c.color = m->settings->color;
        }
        clip = c;
        seg.lensGuard = c.lensGuard;
        seg.stitchMethod = c.stitchMethod;
        seg.lensCalibration = c.lensCalibration;
        seg.seamColourBlend = c.seamColourBlend;
        seg.seamFlow = c.seamFlow;
        own.appendClip(path, m->durationMs, m->fps, m->width, m->height, audioStreamCount(path),
                       false, guards);
        marks = facts.highlightMs;
        break;
    }
    case MediaItem::Kind::Video: {
        seg.flat = true;
        own.appendClip(path, m->durationMs, m->fps, m->width, m->height, audioStreamCount(path),
                       true);
        const OutputSettings &out = m_project->output();
        insets = renderjobs::insetFeed(own, out.width, out.height, m_privacy);
        break;
    }
    case MediaItem::Kind::Audio:
        seg.flat = true; // no picture
        own.addAudioClip(own.addTrack(Track::Kind::Audio), path, m->durationMs, 0);
        break;
    }

    if (!previewing())
        m_sourceSavedPose = m_viewport->Pose();
    m_sourcePath = path;
    m_sourceFps = seg.fps;
    m_sourceDurationMs = m->durationMs;
    m_sourceMarks = marks;
    m_sourcePositionMs = 0;
    m_sourceClip = clip;
    m_sourceVideoClip = videoClip;
    m_sourceClipSel = 0;
    if (m_sourceClip)
        m_captureTimingOn[m_sourceClip->id] = StabilizerCache::captureTimingOn(*m_sourceClip);
    ensureStabilizers(); // before its first frame is shown
    updateFrameViews();
    if (m_sourceClip)
        applyColorGrade(*m_sourceClip);
    syncColourPanel(ColorGrade{});
    syncStabilizationPanel();
    QMetaObject::invokeMethod(m_controller, [ctrl = m_controller, seg, insets] {
        ctrl->showSource(seg, insets);
    });
    m_audioPlayer->showSource(seg, renderjobs::mixClips(own));
    m_playerBar->setSource(QFileInfo(path).fileName());
    m_playerBar->setFrameRate(seg.fps);
    m_playerBar->setCuts({});
    showSourceMarks();
    m_mediaPanel->setPreview(path, false);
    showMediaInfo(path, true);
    updateScreenshotEnabled();
    // A 360 video: clip mode in the timeline's place.
    m_timelineWidget->setVisible(!inClipMode());
    m_clipModeWidget->setVisible(inClipMode());
    if (inClipMode()) {
        m_clipModeWidget->setVideo(QFileInfo(path).fileName(), m->durationMs, seg.fps);
        refreshClipMode();
    } else {
        m_mediaPanel->setPreviewClip(0);
    }
    return true;
}

void MainWindow::leaveSource()
{
    if (!previewing())
        return;
    m_sourcePath.clear();
    m_sourceMarks.clear();
    m_sourceClip.reset();
    m_sourceVideoClip.reset();
    m_sourceClipSel = 0;
    m_clipModeWidget->hide();
    m_timelineWidget->show();
    m_mediaPanel->setPreviewClip(0);
    updateExportEnabled();
    publishStabilizer();
    updateReadProgress();
    updateFrameViews();
    QMetaObject::invokeMethod(m_controller, &PlaybackController::showTimeline);
    m_audioPlayer->showTimeline();
    // The view the timeline was left with; its frames bring their own
    // stabilization, grade and panes again.
    m_viewport->SetPose(m_sourceSavedPose);
    applyStabilization(m_lastPositionMs);
    m_playerBar->setSource(QString());
    m_playerBar->setMarks({}, 0);
    updatePlayerBar();
    m_mediaPanel->setPreview(QString(), false);
    if (const ClipItem *c = m_timeline->clipById(editClipId()))
        syncMediaInfoPanel(*c);
    else
        m_mediaInfoPanel->setNoClip();
    syncColourPanel(ColorGrade{});
    syncStabilizationPanel();
    updateScreenshotEnabled();
    // Space in the Media list previews its file: back on the timeline, it
    // plays the timeline.
    if (m_mediaPanel->isAncestorOf(QApplication::focusWidget()))
        m_timelineWidget->setFocus();
}

void MainWindow::seekSource(qint64 sourceMs, bool pause)
{
    sourceMs = clampToSourceClip(sourceMs); // inside the selected clip
    if (pause && m_playing)
        QMetaObject::invokeMethod(m_controller, "pause", Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_controller, "seekSource", Qt::QueuedConnection,
                              Q_ARG(qint64, sourceMs));
    m_sourcePositionMs = sourceMs;
    m_playerBar->setPosition(sourceMs - sourceBarOffset());
    if (inClipMode())
        m_clipModeWidget->setPosition(sourceMs);
}

bool MainWindow::stepSource(SourceStep step, int direction)
{
    if (!previewing())
        return false;
    const qint64 at = m_sourcePositionMs;
    switch (step) {
    case SourceStep::Frame: {
        // As Timeline::stepFrames does in a clip: the frame shown at `at`
        // (the one starting last by then), and the start of the one wanted.
        const double period = 1000.0 / m_sourceFps;
        const qint64 k = qint64(std::ceil((at - 1) / period - 1e-6)) + direction;
        seekSource(qint64(std::ceil(double(k) * period - 1e-6)), true);
        break;
    }
    case SourceStep::Second:
        seekSource(at + direction * 1000, false);
        break;
    case SourceStep::Edge: // the selected clip's in and out
        if (const MediaClip *mc = selectedSourceClip())
            seekSource(direction < 0 ? mc->clip.trimInMs : mc->clip.trimOutMs, false);
        else
            seekSource(direction < 0 ? 0 : m_sourceDurationMs, false);
        break;
    case SourceStep::Mark: {
        // A mark within a frame of the playhead is the one it's on.
        const qint64 near = std::llround(1000.0 / m_sourceFps / 2);
        qint64 to = -1;
        const MediaItem *m = m_project->mediaPool()->item(m_sourcePath);
        for (const highlight::Mark &mark : m ? m->shownMarks(m_sourceMarks)
                                             : QList<highlight::Mark>()) {
            const qint64 t = mark.sourceMs;
            if (direction > 0 && t > at + near && (to < 0 || t < to))
                to = t;
            if (direction < 0 && t < at - near && (to < 0 || t > to))
                to = t;
        }
        if (to >= 0)
            seekSource(to, false);
        break;
    }
    case SourceStep::None:
        break;
    }
    return true;
}

void MainWindow::showSourceMarks()
{
    const MediaItem *m = previewing() ? m_project->mediaPool()->item(m_sourcePath) : nullptr;
    if (!m) {
        m_playerBar->setMarks({}, 0);
        return;
    }
    // A clip selected: its own marks, on its own time.
    if (const MediaClip *mc = selectedSourceClip()) {
        const ClipItem &c = mc->clip;
        QList<highlight::Mark> shown;
        for (highlight::Mark mark : c.shownMarks(m_sourceMarks))
            if (mark.sourceMs >= c.trimInMs && mark.sourceMs <= c.trimOutMs) {
                mark.sourceMs -= c.trimInMs;
                shown << mark;
            }
        int hidden = 0;
        for (const qint64 t : std::as_const(m_sourceMarks))
            hidden += c.hiddenMarks.contains(t) && t >= c.trimInMs && t <= c.trimOutMs;
        m_playerBar->setMarks(shown, hidden);
        return;
    }
    int hidden = 0;
    for (const qint64 t : std::as_const(m_sourceMarks))
        hidden += m->hiddenMarks.contains(t);
    m_playerBar->setMarks(m->shownMarks(m_sourceMarks), hidden);
}

void MainWindow::undoRedoKeepingSource(const std::function<void()> &step)
{
    const QString path = m_sourcePath;
    const qint64 at = m_sourcePositionMs;
    const bool playing = m_playing;
    const view::Pose pose = m_viewport->Pose();
    const int clip = m_sourceClipSel;
    step(); // rebuilds the project: the timeline is shown again
    if (path.isEmpty() || !m_project->lastStepOnlyMedia() || !showSource(path))
        return;
    selectSourceClip(clip, true); // if it's still there
    m_viewport->SetPose(pose);
    seekSource(at, false);
    if (playing)
        QMetaObject::invokeMethod(m_controller, "play", Qt::QueuedConnection);
}

const ClipItem *MainWindow::settingsClip() const
{
    if (editingSourceSettings())
        return &*m_sourceClip;
    return m_timeline->clipById(editClipId());
}

void MainWindow::setSourceStabilization(const orbiscore::StabConfig &stab)
{
    if (!editingSourceSettings())
        return;
    if (selectedSourceClip()) // the clip's, else the video's
        editSourceClip([&stab](ClipItem &c) { c.stabilization = stab; });
    else
        m_project->mediaPool()->setSettings(m_sourcePath, {stab, m_sourceClip->color});
}

void MainWindow::setSourceGrade(const ColorGrade &grade)
{
    if (!editingSourceSettings())
        return;
    if (selectedSourceClip())
        editSourceClip([&grade](ClipItem &c) { c.setColorGrade(grade); });
    else
        m_project->mediaPool()->setSettings(m_sourcePath, {m_sourceClip->stabilization, grade});
}

void MainWindow::sourceSettingsChanged()
{
    // The video's settings or its clips: what's shown, again.
    rebuildSourceClip();
    showSourceMarks();
}

void MainWindow::updateFrameViews()
{
    // A clip selected in clip mode plays its keyframes; the video, or a
    // file without clips, only its grade (the view is the user's).
    m_frameViews.update(*m_timeline, editingSourceSettings() ? &*m_sourceClip : nullptr,
                        !selectedSourceClip());
}

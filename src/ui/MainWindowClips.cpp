// MainWindow's clip mode: the preview of a 360 video from the Media tab,
// with the clips cut from it (MediaClip, kept in the media pool). The
// timeline's place shows the video, its clips and the selected clip's
// keyframes (ClipModeWidget). With nothing selected the preview is the
// video, with its own settings (MediaItem::settings); with a clip selected
// it's that clip as it exports, the playhead kept inside it, and the
// editing keys and the settings sidebar's Colour and Stabilization act on
// it. A clip goes onto the timeline as a copy, or exports on its own as a
// one-clip timeline (exportMediaClip).

#include "MainWindow.h"

#include <QApplication>
#include <QFileInfo>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>

#include <algorithm>
#include <cmath>

#include "ClipFactsCache.h"
#include "ClipModeWidget.h"
#include "EditToolbar.h"
#include "MediaPoolPanel.h"
#include "PlaybackController.h"
#include "PlayerBar.h"
#include "StabilizerCache.h"
#include "Theme.h"
#include "TimelineWidget.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

namespace {

// A clip's edits onto `to`, a clip of the same file as it would play: what
// a MediaClip keeps (MediaPool), not the file's stitch settings and
// measurements `to` has. Its speed stays: the preview plays at 1x.
void copyEdits(ClipItem &to, const ClipItem &from)
{
    to.trimInMs = from.trimInMs;
    to.trimOutMs = from.trimOutMs;
    to.reframe = from.reframe;
    to.split = from.split;
    to.panes = from.panes;
    to.color = from.color;
    to.effects = from.effects;
    to.stabilization = from.stabilization;
    to.blurPlates = from.blurPlates;
    to.plateScan = from.plateScan;
    to.blurRemovals = from.blurRemovals;
    to.blurAdditions = from.blurAdditions;
    to.marks = from.marks;
    to.hiddenMarks = from.hiddenMarks;
}

} // namespace

void MainWindow::connectClipMode()
{
    connect(m_clipModeWidget, &ClipModeWidget::backRequested, this, &MainWindow::leaveSource);
    connect(m_clipModeWidget, &ClipModeWidget::selectRequested, this,
            [this](int id) { selectSourceClip(id, false); });
    connect(m_clipModeWidget, &ClipModeWidget::seekRequested, this,
            [this](qint64 ms) { seekSource(ms, false); });
    connect(m_clipModeWidget, &ClipModeWidget::scrubRequested, this, [this](qint64 ms) {
        ms = clampToSourceClip(ms);
        QMetaObject::invokeMethod(m_controller, "scrubSource", Qt::QueuedConnection,
                                  Q_ARG(qint64, ms));
        m_sourcePositionMs = ms;
        m_playerBar->setPosition(ms - sourceBarOffset());
        m_clipModeWidget->setPosition(ms);
    });
    connect(m_clipModeWidget, &ClipModeWidget::trimRequested, this,
            [this](int id, qint64 inMs, qint64 outMs) {
                const MediaClip *mc = m_project->mediaPool()->clip(id);
                if (!mc)
                    return;
                ClipItem c = mc->clip;
                c.trimInMs = inMs;
                c.trimOutMs = outMs;
                m_project->mediaPool()->setClip(id, c);
            });
    connect(m_clipModeWidget, &ClipModeWidget::menuRequested, this,
            &MainWindow::showMediaClipMenu);

    connect(m_mediaPanel, &MediaPoolPanel::clipOpenRequested, this, &MainWindow::openMediaClip);
    connect(m_mediaPanel, &MediaPoolPanel::clipMenuRequested, this,
            &MainWindow::showMediaClipMenu);
    connect(m_mediaPanel, &MediaPoolPanel::createClipsRequested, this,
            [this](const QString &path) { showSource(path); });
    connect(m_mediaPanel, &MediaPoolPanel::clipsAddRequested, this, [this](const QList<int> &ids) {
        for (const int id : ids)
            addMediaClipToTimeline(id, -1);
    });
    connect(m_timelineWidget, &TimelineWidget::mediaClipsDropped, this,
            [this](const QList<int> &ids, int index) {
                for (const int id : ids)
                    addMediaClipToTimeline(id, index < 0 ? -1 : index++);
            });
    // A clip's sound on the timeline starts where it's put; the controller
    // sends the file's length on showSource, the selected clip's is shown.
    connect(m_controller, &PlaybackController::durationChanged, this, [this] {
        if (const MediaClip *mc = selectedSourceClip())
            m_playerBar->setDuration(mc->clip.trimOutMs - mc->clip.trimInMs);
    });
}

bool MainWindow::inClipMode() const
{
    return previewing() && m_sourceVideoClip.has_value();
}

const MediaClip *MainWindow::selectedSourceClip() const
{
    if (!inClipMode() || m_sourceClipSel <= 0)
        return nullptr;
    const MediaClip *mc = m_project->mediaPool()->clip(m_sourceClipSel);
    return mc && mc->clip.sourcePath == m_sourcePath ? mc : nullptr;
}

qint64 MainWindow::sourceBarOffset() const
{
    const MediaClip *mc = selectedSourceClip();
    return mc ? mc->clip.trimInMs : 0;
}

qint64 MainWindow::clampToSourceClip(qint64 sourceMs) const
{
    if (const MediaClip *mc = selectedSourceClip())
        return std::clamp(sourceMs, mc->clip.trimInMs, mc->clip.trimOutMs);
    return std::clamp<qint64>(sourceMs, 0, m_sourceDurationMs);
}

ClipItem MainWindow::sourceVideoClip() const
{
    ClipItem c = *m_sourceVideoClip;
    if (const MediaItem *m = m_project->mediaPool()->item(m_sourcePath); m && m->settings) {
        c.stabilization = m->settings->stabilization;
        c.color = m->settings->color;
    }
    return c;
}

void MainWindow::rebuildSourceClip()
{
    if (!inClipMode())
        return;
    if (m_sourceClipSel > 0 && !selectedSourceClip()) // deleted, or undone
        selectSourceClip(0, true);
    ClipItem c = sourceVideoClip();
    if (const MediaClip *mc = selectedSourceClip())
        copyEdits(c, mc->clip);
    const ClipItem before = m_sourceClip.value_or(c);
    const bool stabChanged = !m_sourceClip || !(before.stabilization == c.stabilization);
    m_sourceClip = c;
    updateFrameViews();
    applyColorGrade(c);
    if (stabChanged) {
        // As a timeline clip's (clipStabilizationChanged): the capture-time
        // correction is in the stitched frames, so they're made again when
        // it comes or goes with the stabilization.
        const bool rsOn = StabilizerCache::captureTimingOn(c);
        const bool rsToggled = m_captureTimingOn.value(c.id, false) != rsOn;
        m_captureTimingOn[c.id] = rsOn;
        ensureStabilizers();
        applyStabilization(m_sourcePositionMs);
        if (rsToggled)
            seekSource(m_sourcePositionMs, false);
    }
    // A paused frame takes a new path or split now, not at the next frame.
    if (!m_playing && (before.reframe.keys().size() != c.reframe.keys().size() ||
                       !(before.split.layout == c.split.layout)))
        QMetaObject::invokeMethod(m_controller, "seekSource", Qt::QueuedConnection,
                                  Q_ARG(qint64, m_sourcePositionMs));
    syncColourPanel(c.color);
    syncStabilizationPanel();
    refreshClipMode();
}

void MainWindow::refreshClipMode()
{
    if (!inClipMode())
        return;
    QList<ClipModeWidget::Clip> clips;
    for (const MediaClip &mc : m_project->mediaPool()->clipsOf(m_sourcePath))
        clips << ClipModeWidget::Clip{mc.id, mc.name, mc.clip.trimInMs, mc.clip.trimOutMs,
                                      mc.clip.reframe.isEmpty()};
    m_clipModeWidget->setClips(clips);
    const MediaClip *mc = selectedSourceClip();
    m_clipModeWidget->setSelected(mc ? mc->id : 0);
    m_clipModeWidget->setKeys(mc ? mc->clip.reframe.keyTimes() : QList<qint64>());
    m_clipModeWidget->setPosition(m_sourcePositionMs);
    m_playerBar->setSource(mc ? tr("%1 — %2").arg(QFileInfo(m_sourcePath).fileName(), mc->name)
                              : QFileInfo(m_sourcePath).fileName());
    m_playerBar->setDuration(mc ? mc->clip.trimOutMs - mc->clip.trimInMs : m_sourceDurationMs);
    m_mediaPanel->setPreviewClip(mc ? mc->id : 0);
    updateExportEnabled(); // Ctrl+E exports the selected clip
}

void MainWindow::selectSourceClip(int clipId, bool keepPlaying)
{
    if (!inClipMode())
        return;
    const MediaClip *mc = clipId > 0 ? m_project->mediaPool()->clip(clipId) : nullptr;
    if (mc && mc->clip.sourcePath != m_sourcePath)
        mc = nullptr;
    const int id = mc ? mc->id : 0;
    if (id == m_sourceClipSel && m_sourceClip)
        return;
    if (m_playing && !keepPlaying)
        QMetaObject::invokeMethod(m_controller, "pause", Qt::QueuedConnection);
    m_sourceClipSel = id;
    rebuildSourceClip();
    // The playhead stays, or goes to the clip's in from outside it.
    qint64 at = m_sourcePositionMs;
    if (mc && (at < mc->clip.trimInMs || at > mc->clip.trimOutMs))
        at = mc->clip.trimInMs;
    if (at != m_sourcePositionMs || !keepPlaying)
        seekSource(at, false);
    else
        m_playerBar->setPosition(at - sourceBarOffset());
    showSourceMarks();
}

void MainWindow::editSourceClip(const std::function<void(ClipItem &)> &edit)
{
    const MediaClip *mc = selectedSourceClip();
    if (!mc)
        return;
    ClipItem c = mc->clip;
    edit(c);
    m_project->mediaPool()->setClip(mc->id, c);
}

void MainWindow::startSourceClip()
{
    if (!inClipMode()) {
        m_editToolbar->showNotice(
            tr("The letter I starts a clip in a 360 video's preview: open one from the Media tab"), false);
        return;
    }
    const qint64 at = m_sourcePositionMs;
    if (m_sourceDurationMs - at < ClipItem::kMinTrimMs) {
        m_editToolbar->showNotice(tr("Too near the end of the video to start a clip"), false);
        return;
    }
    // The video's settings, from the playhead to the end; no keyframe: the
    // view stays where it is.
    const ClipItem video = sourceVideoClip();
    ClipItem c;
    c.stabilization = video.stabilization;
    c.color = video.color;
    c.trimInMs = at;
    c.trimOutMs = m_sourceDurationMs;
    const int id = m_project->mediaPool()->addClip(m_sourcePath, c);
    if (id)
        selectSourceClip(id, true); // playback goes on
}

void MainWindow::endSourceClip()
{
    const MediaClip *mc = selectedSourceClip();
    if (!mc) {
        m_editToolbar->showNotice(tr("The letter O ends the selected clip: select one, or start one with the letter I"),
                                  false);
        return;
    }
    const qint64 at = m_sourcePositionMs;
    if (at - mc->clip.trimInMs < ClipItem::kMinTrimMs) {
        m_editToolbar->showNotice(tr("The playhead is before the clip's in"), false);
        return;
    }
    editSourceClip([at](ClipItem &c) { c.trimOutMs = at; });
    if (m_playing)
        QMetaObject::invokeMethod(m_controller, "pause", Qt::QueuedConnection);
    seekSource(at, false);
}

bool MainWindow::trimSourceClipAtPlayhead(bool in)
{
    if (!inClipMode())
        return false;
    const MediaClip *mc = selectedSourceClip();
    if (!mc) {
        m_editToolbar->showNotice(tr("Select a clip to trim it"), false);
        return true;
    }
    const qint64 at = m_sourcePositionMs;
    editSourceClip([at, in](ClipItem &c) {
        if (in)
            c.trimInMs = std::min(at, c.trimOutMs - ClipItem::kMinTrimMs);
        else
            c.trimOutMs = std::max(at, c.trimInMs + ClipItem::kMinTrimMs);
    });
    return true;
}

int MainWindow::sourceClipPane() const
{
    const MediaClip *mc = selectedSourceClip();
    const int pane = m_viewport->ActivePane();
    return mc && pane < mc->clip.paneCount() ? pane : 0;
}

bool MainWindow::keySourceClip(KeyEdit what)
{
    if (!inClipMode())
        return false;
    if (!selectedSourceClip()) {
        m_editToolbar->showNotice(
            tr("The video itself takes no keyframes: select a clip, or start one with the letter I"), false);
        return true;
    }
    const qint64 at = m_sourcePositionMs;
    const int pane = sourceClipPane();
    const view::Pose pose = m_viewport->Pose();
    editSourceClip([&](ClipItem &c) {
        switch (what) {
        case KeyEdit::Set:
            c.upsertReframeKey(at, pose, pane);
            break;
        case KeyEdit::Delete:
            c.removeReframeKeyNear(at, pane);
            break;
        case KeyEdit::Clear:
            c.clearReframe(pane);
            break;
        }
    });
    return true;
}

bool MainWindow::markSourceClip(bool add)
{
    const MediaClip *mc = selectedSourceClip();
    if (!mc)
        return false;
    const qint64 at = m_sourcePositionMs;
    const QList<qint64> camera = m_sourceMarks;
    editSourceClip([&](ClipItem &c) {
        if (add)
            c.addMark(at, camera);
        else
            c.removeMarkNear(at, camera);
    });
    showSourceMarks();
    return true;
}

void MainWindow::openMediaClip(int clipId)
{
    const MediaClip *mc = m_project->mediaPool()->clip(clipId);
    if (!mc)
        return;
    if (m_sourcePath != mc->clip.sourcePath && !showSource(mc->clip.sourcePath))
        return;
    selectSourceClip(clipId, false);
}

void MainWindow::showMediaClipMenu(int clipId, const QPoint &globalPos)
{
    const MediaClip *mc = m_project->mediaPool()->clip(clipId);
    if (!mc)
        return;
    const MediaItem *m = m_project->mediaPool()->item(mc->clip.sourcePath);
    const bool there = m && !m->missing;
    QMenu menu(this);
    QAction *edit = menu.addAction(tr("&Edit"));
    edit->setEnabled(there);
    QAction *rename = menu.addAction(tr("&Rename…"));
    QAction *duplicate = menu.addAction(tr("D&uplicate"));
    QAction *exportClip = menu.addAction(tr("E&xport…"));
    exportClip->setEnabled(there);
    menu.addSeparator();
    QAction *add = menu.addAction(tr("&Add to timeline"));
    add->setEnabled(there);
    menu.addSeparator();
    QAction *remove = menu.addAction(theme::icon(QStringLiteral("trash-2")), tr("&Delete"));
    QAction *chosen = menu.exec(globalPos);
    if (!chosen)
        return;
    if (chosen == edit) {
        openMediaClip(clipId);
    } else if (chosen == rename) {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename clip"), tr("Name:"),
                                                   QLineEdit::Normal, mc->name, &ok);
        if (ok)
            m_project->mediaPool()->renameClip(clipId, name);
    } else if (chosen == duplicate) {
        const int copy = m_project->mediaPool()->duplicateClip(clipId);
        if (copy && inClipMode())
            selectSourceClip(copy, false);
    } else if (chosen == exportClip) {
        exportMediaClip(clipId);
    } else if (chosen == add) {
        addMediaClipToTimeline(clipId, -1);
    } else if (chosen == remove) {
        m_project->mediaPool()->removeClip(clipId); // undoable
    }
}

void MainWindow::addMediaClipToTimeline(int clipId, int index)
{
    const MediaClip *found = m_project->mediaPool()->clip(clipId);
    if (!found)
        return;
    const MediaClip mc = *found; // the pool changes as the timeline takes the file
    const MediaItem *m = m_project->mediaPool()->item(mc.clip.sourcePath);
    if (!m || m->missing)
        return;
    leaveSource(); // to see what changed
    const QString path = m->path;
    const qint64 duration = m->durationMs;
    const double fps = m->fps;
    const int width = m->width, height = m->height;
    const bool wasEmpty = m_timeline->count() == 0;
    const ClipFileFacts facts = m_clipFacts->factsNow(path);
    const int at = index < 0 ? m_timeline->count() : std::min(index, m_timeline->count());
    const int id = m_timeline->insertClip(at, path, duration, fps, width, height,
                                          audioStreamCount(path), false, facts.lensGuards);
    m_timeline->applyClipEdits(id, mc.clip);
    if (wasEmpty) {
        m_clipPath = path;
        m_fps = fps;
    }
}

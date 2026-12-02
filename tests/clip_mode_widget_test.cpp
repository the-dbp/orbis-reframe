// Clip mode's strip (ClipModeWidget), driven with QTest on the offscreen
// platform: the clips' lanes, selecting with a first click and seeking with a
// second, the video's track, the ruler, trimming by an edge, and the
// right-click menu's request. Exit code is the failure count.

#include "ClipModeWidget.h"
#include "Theme.h"

#include "../core/ClipItem.h"

#include <QApplication>
#include <QSignalSpy>
#include <QTest>

#include <cstdio>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                 \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

void testClipMode()
{
    ClipModeWidget w;
    w.resize(1010, 200); // 1 ms per pixel over a 990 px span
    w.show();
    w.setVideo(QStringLiteral("ride.insv"), 99000, 30.0);
    // Two overlapping clips: two lanes. The third fits after the first.
    w.setClips({{1, QStringLiteral("video 1"), 10000, 30000, false},
                {2, QStringLiteral("video 2"), 20000, 40000, true},
                {3, QStringLiteral("video 3"), 50000, 60000, true}});
    const QRect c1 = w.clipRect(1), c2 = w.clipRect(2), c3 = w.clipRect(3);
    CHECK(c1.isValid() && c2.isValid() && c3.isValid());
    CHECK(c2.top() > c1.top()); // stacked where they overlap
    CHECK(c3.top() == c1.top());
    CHECK(c1.top() > w.videoRect().bottom());
    CHECK(std::abs(w.msAt(c1.left()) - 10000) <= 100);

    QSignalSpy select(&w, &ClipModeWidget::selectRequested);
    QSignalSpy seek(&w, &ClipModeWidget::seekRequested);
    QSignalSpy scrub(&w, &ClipModeWidget::scrubRequested);
    QSignalSpy trim(&w, &ClipModeWidget::trimRequested);

    // A first click on a clip selects it; the playhead stays.
    QTest::mouseClick(&w, Qt::LeftButton, {}, c1.center());
    CHECK(select.size() == 1 && select.last().at(0).toInt() == 1);
    CHECK(seek.isEmpty());
    w.setSelected(1);
    // A second one moves the playhead there.
    QTest::mouseClick(&w, Qt::LeftButton, {}, c1.center());
    CHECK(select.size() == 1);
    CHECK(seek.size() >= 1 && std::abs(seek.last().at(0).toLongLong() - w.msAt(c1.center().x())) <= 40);

    // The video's track: back to the video, then seeks.
    QTest::mouseClick(&w, Qt::LeftButton, {}, w.videoRect().center());
    CHECK(select.size() == 2 && select.last().at(0).toInt() == 0);
    w.setSelected(0);
    seek.clear();
    QTest::mouseClick(&w, Qt::LeftButton, {}, w.videoRect().center());
    CHECK(select.size() == 2 && seek.size() >= 1);

    // The ruler seeks in one click, whatever is selected.
    w.setSelected(1);
    seek.clear();
    QTest::mouseClick(&w, Qt::LeftButton, {}, QPoint(w.xAt(70000), w.rulerRect().center().y()));
    CHECK(seek.size() >= 1 && std::abs(seek.first().at(0).toLongLong() - 70000) <= 2);

    // Dragging the selected clip's out edge trims it, the playhead on the
    // edge; the release seeks to it.
    const QPoint edge(c1.right() + 1, c1.center().y());
    QTest::mousePress(&w, Qt::LeftButton, {}, edge);
    QMouseEvent move(QEvent::MouseMove, QPointF(w.xAt(35000), edge.y()),
                     w.mapToGlobal(QPointF(w.xAt(35000), edge.y())), Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&w, &move);
    CHECK(trim.size() == 1);
    CHECK(trim.last().at(0).toInt() == 1);
    CHECK(trim.last().at(1).toLongLong() == 10000);
    CHECK(std::abs(trim.last().at(2).toLongLong() - 35000) <= 40);
    CHECK(!scrub.isEmpty() && scrub.last().at(0).toLongLong() == trim.last().at(2).toLongLong());
    // Not past the in: at least the shortest clip.
    QMouseEvent back(QEvent::MouseMove, QPointF(w.xAt(5000), edge.y()),
                     w.mapToGlobal(QPointF(w.xAt(5000), edge.y())), Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&w, &back);
    CHECK(trim.last().at(2).toLongLong() == 10000 + ClipItem::kMinTrimMs);
    seek.clear();
    QTest::mouseRelease(&w, Qt::LeftButton, {}, QPoint(w.xAt(5000), edge.y()));
    CHECK(seek.size() == 1 && seek.first().at(0).toLongLong() == 30000); // the clip as fed

    // An unselected clip's edge selects it and trims it.
    select.clear();
    const QPoint in3(c3.left(), c3.center().y());
    QTest::mousePress(&w, Qt::LeftButton, {}, in3);
    CHECK(select.size() == 1 && select.last().at(0).toInt() == 3);
    QTest::mouseRelease(&w, Qt::LeftButton, {}, in3);

    // Right-click on a clip asks for its menu.
    QSignalSpy menu(&w, &ClipModeWidget::menuRequested);
    QContextMenuEvent ctx(QContextMenuEvent::Mouse, c2.center(), w.mapToGlobal(c2.center()));
    QApplication::sendEvent(&w, &ctx);
    CHECK(menu.size() == 1 && menu.last().at(0).toInt() == 2);

    // The back button.
    QSignalSpy back2(&w, &ClipModeWidget::backRequested);
    if (auto *b = w.findChild<QWidget *>(QStringLiteral("clipModeBackButton")))
        QTest::mouseClick(b, Qt::LeftButton);
    CHECK(back2.size() == 1);
}

} // namespace

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    theme::apply(app, theme::themes().first());
    testClipMode();
    if (g_failures == 0)
        std::printf("clip_mode_widget_test: all checks passed\n");
    return g_failures;
}

#include "widget/clickableslider.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QMouseEvent>
#include <cstdio>

namespace
{
int failures = 0;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

void pump()
{
    for (int i = 0; i < 4; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

void sendMouse(QWidget &widget, QEvent::Type type, const QPoint &pos,
               Qt::MouseButton button, Qt::MouseButtons buttons)
{
    const QPointF local(pos);
    const QPointF global(widget.mapToGlobal(pos));
    QMouseEvent event(type, local, global, button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(&widget, &event);
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    ClickableSlider slider(Qt::Horizontal);
    slider.setRange(0, 1000);
    slider.resize(300, 24);
    slider.show();
    pump();

    int pressed = 0;
    int released = 0;
    int moved = 0;
    QObject::connect(&slider, &QSlider::sliderPressed, [&] { ++pressed; });
    QObject::connect(&slider, &QSlider::sliderReleased, [&] { ++released; });
    QObject::connect(&slider, &QSlider::sliderMoved, [&](int) { ++moved; });

    const QPoint center(150, slider.height() / 2);
    sendMouse(slider, QEvent::MouseButtonPress, center,
              Qt::LeftButton, Qt::LeftButton);
    check(pressed == 1, "clicking the timeline starts a seek interaction");
    check(qAbs(slider.value() - 500) <= 5,
          "clicking the timeline jumps the slider to the clicked position");

    sendMouse(slider, QEvent::MouseButtonRelease, center,
              Qt::LeftButton, Qt::NoButton);
    check(released == 1, "releasing a timeline click completes the seek");
    check(pressed == 1 && released == 1,
          "a click emits one press and one release");

    const QPoint first(60, slider.height() / 2);
    const QPoint second(240, slider.height() / 2);
    sendMouse(slider, QEvent::MouseButtonPress, first,
              Qt::LeftButton, Qt::LeftButton);
    sendMouse(slider, QEvent::MouseMove, second,
              Qt::NoButton, Qt::LeftButton);
    check(moved >= 1 && qAbs(slider.value() - 800) <= 5,
          "dragging the timeline updates the position");
    sendMouse(slider, QEvent::MouseButtonRelease, second,
              Qt::LeftButton, Qt::NoButton);
    check(pressed == 2 && released == 2 && qAbs(slider.value() - 800) <= 5,
          "releasing a drag completes the seek at the drag position");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("slider_test: all checks passed\n");
    return 0;
}

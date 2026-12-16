#pragma once

#include <QSlider>
#include <QMouseEvent>
#include <QKeyEvent>

/// A QSlider that jumps directly to the clicked position and supports drag.
class ClickableSlider : public QSlider
{
    Q_OBJECT

public:
    explicit ClickableSlider(Qt::Orientation orientation, QWidget *parent = nullptr)
        : QSlider(orientation, parent) {}

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && isEnabled()) {
            m_dragging = true;
            setFocus(Qt::MouseFocusReason);
            const int val = posToValue(event->position().toPoint());
            setSliderDown(true);
            setSliderPosition(val);
            setValue(val);
            event->accept();
            return;
        }
        QSlider::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (m_dragging && (event->buttons() & Qt::LeftButton)) {
            const int val = posToValue(event->position().toPoint());
            setSliderPosition(val);
            setValue(val);
            emit sliderMoved(val);
            event->accept();
            return;
        }
        QSlider::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (m_dragging && event->button() == Qt::LeftButton) {
            const int val = posToValue(event->position().toPoint());
            setSliderPosition(val);
            setValue(val);
            m_dragging = false;
            setSliderDown(false);
            event->accept();
            return;
        }
        QSlider::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        QSlider::keyPressEvent(event);
        switch (event->key()) {
        case Qt::Key_Left:
        case Qt::Key_Right:
        case Qt::Key_Up:
        case Qt::Key_Down:
        case Qt::Key_PageUp:
        case Qt::Key_PageDown:
        case Qt::Key_Home:
        case Qt::Key_End:
            emit sliderPressed();
            emit sliderReleased();
            break;
        default:
            break;
        }
    }

private:
    bool m_dragging = false;

    int posToValue(const QPoint &pos) const
    {
        const int span  = orientation() == Qt::Horizontal ? width() : height();
        const int pixel = orientation() == Qt::Horizontal ? pos.x() : (height() - pos.y());
        if (span <= 0) return minimum();
        const int val = minimum() + (maximum() - minimum()) * pixel / span;
        return qBound(minimum(), val, maximum());
    }
};

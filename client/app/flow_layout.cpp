#include "app/flow_layout.hpp"

#include <algorithm>

namespace openspeak::app {

FlowLayout::~FlowLayout() { qDeleteAll(items_); }

QLayoutItem* FlowLayout::takeAt(int index) {
    return index >= 0 && index < items_.size() ? items_.takeAt(index) : nullptr;
}

int FlowLayout::gap() const { return std::max(spacing(), 6); }

QSize FlowLayout::sizeHint() const {
    int width = 0, height = 0;
    for (const auto* item : items_) {
        if (item->isEmpty())
            continue;
        width += item->sizeHint().width() + (width > 0 ? gap() : 0);
        height = std::max(height, item->sizeHint().height());
    }
    const auto around = contentsMargins();
    return {width + around.left() + around.right(), height + around.top() + around.bottom()};
}

QSize FlowLayout::minimumSize() const {
    QSize size;
    for (const auto* item : items_)
        if (!item->isEmpty())
            size = size.expandedTo(item->minimumSize());
    return size.grownBy(contentsMargins());
}

void FlowLayout::setGeometry(const QRect& area) {
    QLayout::setGeometry(area);
    arrange(area, true);
}

int FlowLayout::arrange(const QRect& area, bool move) const {
    const auto around = contentsMargins();
    const auto inside = area.marginsRemoved(around);
    int x = inside.x(), y = inside.y(), line = 0;
    for (auto* item : items_) {
        if (item->isEmpty())
            continue;
        const auto size = item->sizeHint();
        if (line > 0 && x + size.width() > inside.x() + inside.width()) {
            x = inside.x();
            y += line + gap();
            line = 0;
        }
        if (move)
            item->setGeometry({QPoint{x, y}, QSize{std::min(size.width(), inside.width()), size.height()}});
        x += size.width() + gap();
        line = std::max(line, size.height());
    }
    return y + line - area.y() + around.bottom();
}

}  // namespace openspeak::app

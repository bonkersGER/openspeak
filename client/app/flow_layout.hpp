#pragma once

#include <QLayout>

namespace openspeak::app {

/// From left to right, and on to the next line where there is no more room, like the words of a text.
class FlowLayout : public QLayout {
public:
    explicit FlowLayout(QWidget* parent = nullptr) : QLayout{parent} {}
    ~FlowLayout() override;

    void addItem(QLayoutItem* item) override { items_ << item; }
    int count() const override { return static_cast<int>(items_.size()); }
    QLayoutItem* itemAt(int index) const override { return items_.value(index); }
    QLayoutItem* takeAt(int index) override;
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange({0, 0, width, 0}, false); }
    QSize sizeHint() const override;
    /// Room for the widest one.
    QSize minimumSize() const override;
    void setGeometry(const QRect& area) override;

private:
    /// Tells how high all of them are together.
    int arrange(const QRect& area, bool move) const;
    int gap() const;

    QList<QLayoutItem*> items_;
};

}  // namespace openspeak::app

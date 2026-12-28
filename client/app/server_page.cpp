#include "app/server_page.hpp"

#include <algorithm>
#include <functional>
#include <set>
#include <utility>
#include <vector>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCollator>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDrag>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QMimeData>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTextDocument>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "app/chat.hpp"
#include "app/connection_status.hpp"
#include "app/icons.hpp"
#include "app/menu_parts.hpp"
#include "app/secrets.hpp"

namespace openspeak::app {
namespace {

/// Orders names the way people do: "Gast2" before "Gast10", "anna" next to "Anna". Numbers are
/// compared here, because Qt's collator ignores its numeric mode on Linux.
int compareNames(const QCollator& collator, const QString& a, const QString& b) {
    qsizetype i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const bool digitA = a[i].isDigit(), digitB = b[j].isDigit();
        auto end = [](const QString& text, qsizetype from, bool digits) {
            while (from < text.size() && text[from].isDigit() == digits)
                ++from;
            return from;
        };
        const auto endA = end(a, i, digitA), endB = end(b, j, digitB);
        int order = 0;
        if (digitA && digitB) {
            auto number = [](const QString& text, qsizetype from, qsizetype to) {
                while (from + 1 < to && text[from] == u'0')
                    ++from;
                return QStringView{text}.sliced(from, to - from);
            };
            const auto x = number(a, i, endA), y = number(b, j, endB);
            order = x.size() != y.size() ? (x.size() < y.size() ? -1 : 1) : x.compare(y);
        } else {
            order = collator.compare(QStringView{a}.sliced(i, endA - i), QStringView{b}.sliced(j, endB - j));
        }
        if (order != 0)
            return order;
        i = endA;
        j = endB;
    }
    return (i < a.size()) - (j < b.size());
}

/// Lets the style sheet look at the properties of a widget again.
void restyle(QWidget* widget) {
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

constexpr int kIdRole = Qt::UserRole;
constexpr int kLookRole = Qt::UserRole + 1;  ///< What is currently shown, to avoid repainting.
constexpr int kScreenColumn = 1;
constexpr int kCameraColumn = 2;
constexpr int kBadgeColumn = 3;  ///< Hidden while nobody has any.
enum ItemType { kChannel = QTreeWidgetItem::UserType, kUser };
constexpr int kNoteRole = Qt::UserRole + 2;   ///< Shown on the right of a channel.
constexpr int kOwnRole = Qt::UserRole + 3;    ///< Whether we are in this channel.
constexpr int kWatchRole = Qt::UserRole + 4;  ///< Whether their screen can be watched by a button.
constexpr int kBadgesRole = Qt::UserRole + 5;      ///< List of icons, from left to right.
constexpr int kBadgeNamesRole = Qt::UserRole + 6;  ///< What each of them means.
constexpr int kNoteMargin = 10;
constexpr int kBadgeSize = 18;
constexpr int kBadgeStep = kBadgeSize + 4;
/// More would leave no room for the name. All are named when pointing at the last one.
constexpr int kMaxBadges = 5;
constexpr int kMaxReason = 200;
/// From this width on, the chat is next to the channels instead of below them.
constexpr int kWideFrom = 760;
/// How long it stays visible who has whispered. Pauses between words must not make it flicker.
constexpr int kWhispererMs = 3000;
/// The same for talking although the microphone is off.
constexpr int kUnheardMs = 3000;

QFont smaller(QFont font) {
    font.setPointSizeF(font.pointSizeF() * 0.9);
    return font;
}

/// Of the column with the button to watch a screen, which says one of two things.
int watchButtonWidth(const QFont& font) {
    auto bold = smaller(font);
    bold.setWeight(QFont::DemiBold);
    const QFontMetrics metrics{bold};
    return std::max(metrics.horizontalAdvance(ServerPage::tr("Watch")), metrics.horizontalAdvance(ServerPage::tr("Close"))) + 32;
}

/// Draws the symbols of somebody's groups in a row, at the right edge, and names the one under
/// the pointer.
class BadgeDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const auto badges = index.data(kBadgesRole).toList();
        for (qsizetype i = 0; i < badges.size(); ++i)
            badges[i].value<QIcon>().paint(painter, place(option.rect, i, badges.size()));
    }

    bool helpEvent(QHelpEvent* event, QAbstractItemView* view, const QStyleOptionViewItem& option,
                   const QModelIndex& index) override {
        const auto count = index.data(kBadgesRole).toList().size();
        const auto names = index.data(kBadgeNamesRole).toStringList();
        for (qsizetype i = 0; event->type() == QEvent::ToolTip && i < count; ++i) {
            const auto badge = place(option.rect, i, count).adjusted(-2, -4, 2, 4);
            if (badge.contains(event->pos())) {
                // The last one also stands for those there is no room for.
                const auto text = i + 1 < count ? names.value(i) : names.mid(i).join(u'\n');
                QToolTip::showText(event->globalPos(), Qt::convertFromPlainText(text), view->viewport(), badge);
                return true;
            }
        }
        return QStyledItemDelegate::helpEvent(event, view, option, index);
    }

private:
    static QRect place(const QRect& cell, qsizetype index, qsizetype count) {
        return {cell.right() + 1 - 6 - static_cast<int>(count - index) * kBadgeStep + kBadgeStep - kBadgeSize,
                cell.top() + (cell.height() - kBadgeSize) / 2, kBadgeSize, kBadgeSize};
    }
};

/// Leaves out as much of a channel's name as the note on its right needs.
class NameDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        auto cell = option;
        if (const auto note = index.data(kNoteRole).toString(); !note.isEmpty() && option.widget) {
            const auto* view = static_cast<const QAbstractItemView*>(option.widget)->viewport();
            const int left = view->width() - 2 * kNoteMargin - QFontMetrics{smaller(option.widget->font())}.horizontalAdvance(note);
            cell.rect.setRight(std::max(cell.rect.left(), std::min(cell.rect.right(), left)));
        }
        QStyledItemDelegate::paint(painter, cell, index);
    }
};

/// The tree, where people can be dragged onto channels to move them.
class ChannelTree : public QTreeWidget {
public:
    using Sessions = std::vector<std::uint32_t>;
    /// Whether anybody of them may be moved into this channel.
    std::function<bool(const Sessions& sessions, std::uint32_t channel)> mayMove;
    std::function<void(const Sessions& sessions, std::uint32_t channel)> move;
    /// Whether we watch the screen of this session.
    std::function<bool(std::uint32_t session)> watching;

    ChannelTree() {
        setDragEnabled(true);
        setAcceptDrops(true);
        setDropIndicatorShown(false);
    }

    /// Forgets the highlighted channel, whose item is about to go.
    void forgetTarget() { target_ = nullptr; }

    /// The people selected, without the channels that may be selected with them.
    Sessions selectedPeople() const {
        Sessions people;
        for (const auto* item : selectedItems())
            if (item->type() == kUser)
                people.push_back(item->data(0, kIdRole).toUInt());
        return people;
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        several_ = selectedPeople().size() > 1;
        QTreeWidget::paintEvent(event);
    }

    void selectionChanged(const QItemSelection& selected, const QItemSelection& deselected) override {
        QTreeWidget::selectionChanged(selected, deselected);
        viewport()->update();  // All of them look different once there are several.
    }

    void drawRow(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const auto* item = itemFromIndex(index);
        if (!item)
            return;
        // Channels are bars, and people stand below them on the plain background.
        const bool channel = item->type() == kChannel, own = item->data(0, kOwnRole).toBool();
        int depth = channel ? 0 : -1;
        for (const auto* around = item->parent(); around; around = around->parent())
            ++depth;
        const auto row = QRectF{static_cast<double>(depth * indentation() - horizontalOffset()),
                                static_cast<double>(option.rect.y()), 0, static_cast<double>(option.rect.height())}
                             .adjusted(0.5, 1.5, 0, -1.5);
        const auto bar = QRectF{row.topLeft(), QPointF{viewport()->width() - 0.5, row.bottom()}};
        const bool hovered = viewport()->underMouse() && itemAt(viewport()->mapFromGlobal(QCursor::pos())) == item;
        const auto accent = palette().color(QPalette::Accent), marked = palette().color(QPalette::AlternateBase);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        // A single one has only the frame of the current item, as clicking somebody means little.
        const bool chosen = several_ && !channel && item->isSelected();
        painter->setPen(item == target_ || chosen             ? QPen{accent}
                        : item == currentItem() && hasFocus() ? QPen{palette().color(QPalette::PlaceholderText)}
                        : own && hovered                      ? QPen{palette().color(QPalette::Mid)}
                                                              : QPen{Qt::NoPen});
        painter->setBrush(own || hovered || item == target_ || chosen ? QBrush{marked}
                          : channel                         ? palette().brush(QPalette::Midlight)
                                                            : QBrush{});
        painter->drawRoundedRect(bar, 6, 6);
        if (own) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(accent);
            painter->drawRoundedRect(QRectF{bar.left(), bar.top() + 4, 3, bar.height() - 8}, 1.5, 1.5);
        }
        painter->restore();
        QTreeWidget::drawRow(painter, option, index);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        auto small = smaller(font());
        if (const auto note = item->data(0, kNoteRole).toString(); !note.isEmpty()) {
            painter->setFont(small);
            painter->setPen(palette().color(QPalette::PlaceholderText));
            painter->drawText(bar.adjusted(0, 0, -kNoteMargin, 0), Qt::AlignRight | Qt::AlignVCenter, note);
        }
        if (item->data(0, kWatchRole).toBool()) {
            const bool on = watching && watching(item->data(0, kIdRole).toUInt());
            const QRectF button = QRectF{static_cast<double>(header()->sectionViewportPosition(kScreenColumn)), bar.y(),
                                         static_cast<double>(header()->sectionSize(kScreenColumn)), bar.height()}
                                      .adjusted(2, 2, -4, -2);
            small.setWeight(QFont::DemiBold);
            painter->setFont(small);
            painter->setPen(accent);
            painter->setBrush(on ? QBrush{accent} : QBrush{});
            painter->drawRoundedRect(button, 6, 6);
            painter->setPen(on ? palette().color(QPalette::Base) : accent);
            painter->drawText(button, Qt::AlignCenter, on ? ServerPage::tr("Close") : ServerPage::tr("Watch"));
        }
        painter->restore();
    }

    /// Of those among them who may be moved from where they are.
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override {
        QByteArrayList sessions;
        for (const auto* item : items)
            if (item->type() == kUser && item->flags() & Qt::ItemIsDragEnabled)
                sessions << QByteArray::number(item->data(0, kIdRole).toUInt());
        auto* dragged = new QMimeData;
        dragged->setData(QString{ServerPage::kSessionMime}, sessions.join(' '));
        return dragged;
    }

    void startDrag(Qt::DropActions) override {
        const auto* item = currentItem();
        if (!item || item->type() != kUser)
            return;
        auto* drag = new QDrag{this};
        drag->setMimeData(mimeData(item->isSelected() ? selectedItems() : QList{currentItem()}));
        drag->setPixmap(item->icon(0).pixmap(iconSize()));
        drag->exec(Qt::MoveAction);
        highlight(nullptr);
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        event->setAccepted(event->mimeData()->hasFormat(QString{ServerPage::kSessionMime}));
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        auto* channel = target(event);
        highlight(channel);
        if (channel) {
            event->setDropAction(Qt::MoveAction);
            event->accept();
        } else {
            event->ignore();
        }
    }

    void dragLeaveEvent(QDragLeaveEvent*) override { highlight(nullptr); }

    void dropEvent(QDropEvent* event) override {
        highlight(nullptr);
        auto* channel = target(event);
        if (!channel) {
            event->ignore();
            return;
        }
        move(sessions(event), channel->data(0, kIdRole).toUInt());
        event->setDropAction(Qt::MoveAction);
        event->accept();
    }

private:
    static Sessions sessions(const QDropEvent* event) {
        Sessions result;
        for (const auto& session : event->mimeData()->data(QString{ServerPage::kSessionMime}).split(' '))
            result.push_back(session.toUInt());
        return result;
    }

    /// The channel under the pointer, also when it points at somebody in it, if anybody who is
    /// dragged may go there.
    QTreeWidgetItem* target(const QDropEvent* event) const {
        auto* item = itemAt(event->position().toPoint());
        if (item && item->type() == kUser)
            item = item->parent();
        if (!item || item->type() != kChannel || !event->mimeData()->hasFormat(QString{ServerPage::kSessionMime}))
            return nullptr;
        return mayMove && mayMove(sessions(event), item->data(0, kIdRole).toUInt()) ? item : nullptr;
    }

    void highlight(QTreeWidgetItem* channel) {
        if (channel == target_)
            return;
        target_ = channel;
        viewport()->update();
    }

    QTreeWidgetItem* target_ = nullptr;
    bool several_ = false;  ///< Whether several people are selected.
};

/// A small window with a form.
struct Question : QDialog {
    Question(QWidget* parent, const QString& title, const QString& action) : QDialog{parent} {
        setWindowTitle(title);
        setMinimumWidth(340);
        confirm = buttons->addButton(action, QDialogButtonBox::AcceptRole);
        buttons->addButton(QDialogButtonBox::Cancel)->setText(ServerPage::tr("Cancel"));
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        auto* layout = new QVBoxLayout{this};
        layout->addLayout(form);
        layout->addWidget(buttons);
    }
    QFormLayout* form = new QFormLayout;
    QDialogButtonBox* buttons = new QDialogButtonBox;
    QPushButton* confirm = nullptr;
};

}  // namespace

ServerPage::ServerPage(Connection& connection, Audio& audio, QWidget* parent)
    : QWidget{parent}, connection_{connection}, audio_{audio}, stats_{connection, audio} {
    title_ = new QLabel;
    title_->setObjectName("serverTitle");
    title_->setTextFormat(Qt::PlainText);
    status_ = new QLabel;
    status_->setObjectName("status");
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);

    auto* tree = new ChannelTree;
    tree->mayMove = [this](const auto& sessions, std::uint32_t channel) { return !movable(sessions, channel).empty(); };
    tree->move = [this](const auto& sessions, std::uint32_t channel) {
        connection_.move(movable(sessions, channel), channel);
    };
    tree->watching = [this](std::uint32_t session) { return connection_.isWatching(session); };
    tree->viewport()->setAttribute(Qt::WA_Hover);
    tree_ = tree;
    tree_->setObjectName("tree");
    tree_->setColumnCount(4);
    tree_->setHeaderHidden(true);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(kScreenColumn, QHeaderView::Fixed);
    tree_->header()->setMinimumSectionSize(30);
    tree_->setColumnHidden(kScreenColumn, true);
    tree_->header()->setSectionResizeMode(kCameraColumn, QHeaderView::Fixed);
    tree_->header()->resizeSection(kCameraColumn, 30);
    tree_->header()->setSectionResizeMode(kBadgeColumn, QHeaderView::Fixed);
    tree_->setColumnHidden(kBadgeColumn, true);
    tree_->setItemDelegateForColumn(0, new NameDelegate{tree_});
    tree_->setItemDelegateForColumn(kBadgeColumn, new BadgeDelegate{tree_});
    tree_->setAccessibleName(tr("Channels and people"));
    tree_->setExpandsOnDoubleClick(false);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setIconSize({18, 18});
    // Qt's usual step is wide; deep channel trees would move far to the right.
    tree_->setIndentation(18);
    tree_->setUniformRowHeights(true);

    chat_ = new Chat{connection_};
    connect(chat_, &Chat::attentionWanted, this, &ServerPage::attentionWanted);

    parts_ = new QSplitter{Qt::Vertical};
    parts_->setObjectName("parts");
    side_ = new QWidget;
    auto* side = new QVBoxLayout{side_};
    side->setContentsMargins(0, 14, 0, 0);
    for (auto* label : {title_, status_})
        label->setContentsMargins(16, 0, 16, 0);
    side->addWidget(title_);
    side->addWidget(status_);
    side->addWidget(tree_, 1);
    parts_->addWidget(side_);
    parts_->addWidget(chat_);
    parts_->setStretchFactor(0, 3);
    parts_->setStretchFactor(1, 2);
    parts_->setChildrenCollapsible(false);
    parts_->setHandleWidth(1);

    whisperText_ = new QLabel;
    whisperText_->setObjectName("whisperText");
    whisperText_->setTextFormat(Qt::PlainText);
    whisperText_->setWordWrap(true);
    whisperButton_ = new QPushButton{tr("Hold to whisper")};
    whisperButton_->setObjectName("whisper");
    whisperClear_ = new QPushButton{tr("Clear", "whispering")};
    whisperClear_->setObjectName("whisperClear");
    whisperClear_->setToolTip(tr("Forget whom you whisper to"));
    whisperBar_ = new QWidget;
    auto* whisper = new QHBoxLayout{whisperBar_};
    whisper->setContentsMargins({});
    whisper->addWidget(whisperText_, 1);
    whisper->addWidget(whisperButton_);
    whisper->addWidget(whisperClear_);
    shareText_ = new QLabel;
    shareText_->setObjectName("shareText");
    shareText_->setTextFormat(Qt::PlainText);
    shareText_->setWordWrap(true);
    shareCodec_ = new QLabel;
    shareCodec_->setObjectName("shareCodec");
    shareCodec_->setTextFormat(Qt::PlainText);
    shareChange_ = new QPushButton{tr("Change…")};
    shareChange_->setObjectName("shareChange");
    shareChange_->setToolTip(tr("Share another screen or window, or in another quality. Those watching stay."));
    shareStop_ = new QPushButton{tr("Stop sharing")};
    shareStop_->setObjectName("shareStop");
    shareBar_ = new QWidget;
    auto* shareControls = new QHBoxLayout;
    shareControls->addWidget(shareCodec_, 1);
    shareControls->addWidget(shareChange_);
    shareControls->addWidget(shareStop_);
    sharing_ = new QBoxLayout{QBoxLayout::TopToBottom, shareBar_};
    sharing_->setContentsMargins({});
    sharing_->addWidget(shareText_, 1);
    sharing_->addLayout(shareControls);
    hint_ = new QLabel;
    hint_->setObjectName("hint");
    hint_->setTextFormat(Qt::PlainText);
    own_ = new QLabel;
    own_->setTextFormat(Qt::PlainText);
    microphone_ = new QPushButton;
    microphone_->setObjectName("microphone");
    sound_ = new QPushButton;
    sound_->setObjectName("sound");
    share_ = new QPushButton;
    share_->setObjectName("share");
    share_->setAccessibleName(tr("Share screen"));
    camera_ = new QPushButton;
    camera_->setObjectName("camera");
    camera_->setAccessibleName(tr("Camera"));
    priority_ = new QPushButton;
    priority_->setObjectName("priority");
    priority_->setAccessibleName(tr("Speak with priority"));
    priority_->setVisible(false);
    link_ = new QPushButton;
    link_->setObjectName("link");
    link_->setAccessibleName(tr("Connection status"));
    linkStatus_ = new ConnectionStatus{stats_, connection_, this};
    settings_ = new QPushButton;
    settings_->setObjectName("serverSettings");
    settings_->setToolTip(tr("Settings"));
    settings_->setAccessibleName(tr("Settings"));
    disconnect_ = new QPushButton;
    disconnect_->setObjectName("disconnect");
    disconnect_->setToolTip(tr("Disconnect"));
    disconnect_->setAccessibleName(tr("Disconnect"));

    // Those of microphone and sound tell whether they are on, see updateState().
    captions_ = {{microphone_, {}},
                 {sound_, {}},
                 {share_, {tr("Screen", "button")}},
                 {camera_, {tr("Camera")}},
                 {priority_, {tr("Priority", "button")}},
                 {link_, {tr("Connection", "button")}},
                 {settings_, {tr("Settings")}},
                 {disconnect_, {tr("Disconnect")}}};
    for (const auto& [button, captions] : captions_) {
        button->setProperty("bar", true);  // For the style sheet.
        button->setIconSize({19, 19});
    }

    // Hardly anybody would find a menu that only a right click opens.
    const auto withArrow = [this](QPushButton* button, Device device, const QString& name) {
        auto* arrow = new QPushButton;
        arrow->setObjectName(button->objectName() + QStringLiteral("Menu"));
        arrow->setIcon(QIcon{QStringLiteral(":/icons/chevron-up.svg")});
        arrow->setIconSize({10, 10});
        arrow->setToolTip(name);
        arrow->setAccessibleName(name);
        arrow->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        arrow->setProperty("arrow", true);
        button->setProperty("joined", true);
        arrows_[button] = arrow;
        auto* both = new QWidget;
        both->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        auto* row = new QHBoxLayout{both};
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(0);
        row->addWidget(button);
        row->addWidget(arrow);
        button->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(button, &QWidget::customContextMenuRequested, this, [this, button, device](const QPoint& at) {
            Q_EMIT deviceMenuRequested(device, button->mapToGlobal(at), false);
        });
        connect(arrow, &QPushButton::clicked, this, [this, button, device] {
            Q_EMIT deviceMenuRequested(device, button->mapToGlobal(QPoint{0, 0}), true);
        });
        return both;
    };
    controls_ = new QHBoxLayout;
    controls_->addWidget(withArrow(microphone_, Device::Microphone, tr("Choose the microphone and its volume")));
    controls_->addWidget(withArrow(sound_, Device::Speaker, tr("Choose the speaker and the volume")));
    controls_->addWidget(share_);
    controls_->addWidget(withArrow(camera_, Device::Camera, tr("Choose the camera or turn its picture")));
    controls_->addWidget(priority_);
    controls_->addStretch(1);
    controls_->addWidget(link_);
    controls_->addWidget(settings_);
    controls_->addWidget(disconnect_);
    // Next to the buttons, the text gives way.
    for (auto* label : {own_, hint_})
        label->setMinimumWidth(1);
    auto* who = new QVBoxLayout;
    who->setSpacing(0);
    who->addWidget(own_);
    who->addWidget(hint_);
    bottom_ = new QBoxLayout{QBoxLayout::TopToBottom};
    bottom_->addLayout(who);
    bottom_->addLayout(controls_);
    footer_ = new QFrame;
    footer_->setObjectName("footer");
    auto* footer = new QVBoxLayout{footer_};
    footer->setContentsMargins(16, 10, 10, 10);
    footer->addWidget(shareBar_);
    footer->addWidget(whisperBar_);
    footer->addLayout(bottom_);
    auto* layout = new QVBoxLayout{this};  // From edge to edge, with lines between.
    layout->setContentsMargins({});
    layout->setSpacing(0);
    layout->addWidget(parts_, 1);
    layout->addWidget(footer_);
    dress();

    connect(&connection_, &Connection::stateChanged, this, &ServerPage::updateState);
    // Several changes often come at once, and every new tree takes a click just begun with it.
    treeTimer_.setSingleShot(true);
    treeTimer_.setInterval(0);
    connect(&treeTimer_, &QTimer::timeout, this, &ServerPage::rebuildTree);
    connect(&connection_, &Connection::iconsChanged, &treeTimer_, qOverload<>(&QTimer::start));
    // Being muted by a moderator changes what the status says.
    connect(&connection_, &Connection::serverChanged, this, &ServerPage::updateState);
    connect(&connection_, &Connection::whisperChanged, this, &ServerPage::updateWhisper);
    connect(&connection_, &Connection::sharingChanged, this, &ServerPage::updateSharing);
    connect(&connection_, &Connection::watchingChanged, tree_->viewport(), qOverload<>(&QWidget::update));
    connect(&connection_, &Connection::cameraChanged, this, &ServerPage::updateCamera);
    connect(&connection_, &Connection::stateChanged, this, &ServerPage::updateCamera);
    connect(&connection_, &Connection::serverChanged, this, &ServerPage::updateCamera);
    connect(&connection_, &Connection::cameraShown, this, [this](const User& user) {
        log(tr("%1 has turned the camera on. Click the camera next to the name to see the cameras.")
                .arg(QString::fromStdString(user.nickname)));
    });
    connect(camera_, &QPushButton::clicked, this, &ServerPage::cameraRequested);
    connect(&connection_, &Connection::screenShared, this, [this](const User& user) {
        log(tr("%1 is sharing a screen. Click \"Watch\" next to the name to see it.")
                .arg(QString::fromStdString(user.nickname)));
    });
    connect(&connection_, &Connection::problem, this, &ServerPage::log);
    // Not from within the click or the message of the server, as the question stays open.
    connect(&connection_, &Connection::channelPasswordNeeded, this, &ServerPage::askForPassword, Qt::QueuedConnection);
    // Who comes and goes elsewhere shows in the tree, and would bury what people write.
    const auto isHere = [this](std::uint32_t channel) {
        const auto* self = connection_.self();
        return self && self->channelId == channel;
    };
    connect(&connection_, &Connection::userJoined, this, [this, isHere](const User& user) {
        if (isHere(user.channelId))
            log(tr("%1 connected").arg(QString::fromStdString(user.nickname)));
    });
    connect(&connection_, &Connection::userLeft, this, [this, isHere](const User& user) {
        if (isHere(user.channelId))
            log(tr("%1 disconnected").arg(QString::fromStdString(user.nickname)));
    });
    connect(&connection_, &Connection::userMoved, this, [this, isHere](const User& user, std::uint32_t from) {
        if (user.sessionId == connection_.server().ownSessionId)
            log(tr("You are now in %1").arg(channelName(user.channelId)));
        else if (isHere(user.channelId) || isHere(from))
            log(tr("%1 went to %2", "a person, a channel")
                    .arg(QString::fromStdString(user.nickname), channelName(user.channelId)));
        updateState();  // Whether we may speak depends on the channel.
    });
    for (const auto signal : {&QPushButton::pressed, &QPushButton::released})
        connect(whisperButton_, signal, this, &ServerPage::updateWhisper);
    connect(whisperClear_, &QPushButton::clicked, &connection_, &Connection::clearWhisper);
    for (const auto signal : {&QPushButton::pressed, &QPushButton::released})
        connect(priority_, signal, this, &ServerPage::updatePriority);
    connect(microphone_, &QPushButton::clicked, this,
            [this] { connection_.setMuted(!connection_.muted() && !connection_.deafened()); });
    connect(sound_, &QPushButton::clicked, this,
            [this] { connection_.setDeafened(!connection_.deafened()); });
    connect(share_, &QPushButton::clicked, this, [this] {
        if (connection_.sharing())
            connection_.stopSharing();
        else
            Q_EMIT shareRequested();
    });
    connect(shareChange_, &QPushButton::clicked, this, &ServerPage::shareRequested);
    connect(shareStop_, &QPushButton::clicked, &connection_, &Connection::stopSharing);
    connect(tree_, &QTreeWidget::itemClicked, this, [this](const QTreeWidgetItem* item, int column) {
        if (item->type() == kUser && column == kCameraColumn && !item->icon(kCameraColumn).isNull()) {
            Q_EMIT camerasRequested();
            return;
        }
        if (item->type() != kUser || column != kScreenColumn)
            return;
        const auto& users = connection_.server().users;
        const auto user = users.find(item->data(0, kIdRole).toUInt());
        // The symbol turns a screen on and off, also next to others already being watched.
        if (user != users.end() && connection_.isWatching(user->first))
            connection_.stopWatching(user->first);
        else if (user != users.end() && connection_.mayWatch(user->second))
            connection_.watch(user->first);
    });
    connect(settings_, &QPushButton::clicked, this, &ServerPage::settingsRequested);
    connect(link_, &QPushButton::clicked, this, [this] { linkStatus_->popUp(link_); });
    connect(&stats_, &ConnectionStats::updated, this, &ServerPage::updateLink);
    connect(disconnect_, &QPushButton::clicked, &connection_, &Connection::close);
    // Covers double click and the enter key.
    connect(tree_, &QTreeWidget::itemActivated, this, &ServerPage::joinSelected);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        QMenu menu;
        fillMenu(menu, tree_->itemAt(position));
        if (!menu.isEmpty())
            menu.exec(tree_->viewport()->mapToGlobal(position));
    });
    const auto remember = [this](const QTreeWidgetItem* item, bool collapsed) {
        const auto id = item->data(0, kIdRole).toUInt();
        if (collapsed)
            collapsed_.insert(id);
        else
            collapsed_.remove(id);
    };
    connect(tree_, &QTreeWidget::itemCollapsed, this,
            [remember](const QTreeWidgetItem* item) { remember(item, true); });
    connect(tree_, &QTreeWidget::itemExpanded, this,
            [remember](const QTreeWidgetItem* item) { remember(item, false); });
    connect(&speakingTimer_, &QTimer::timeout, this, &ServerPage::updateSpeaking);
    // What encodes is known only once pictures go out, and may change while sharing.
    connect(&shareTimer_, &QTimer::timeout, this, &ServerPage::updateShareCodec);
    shareTimer_.setInterval(1000);
    speakingTimer_.setInterval(60);
    updateState();
}

void ServerPage::setTransmitHint(const QString& hint) {
    transmitHint_ = hint;
    updateHint();
    fitButtons();
}

void ServerPage::setWhisperKey(const QString& name) {
    whisperKey_ = name;
    updateWhisper();
}

void ServerPage::setPriorityKey(const QString& name) {
    priorityKey_ = name;
    updatePriority();
}

void ServerPage::setButtonTexts(bool texts) {
    buttonTexts_ = texts;
    fitButtons();
}

void ServerPage::updatePriority() {
    const bool allowed = connection_.state() == Connection::State::Online && connection_.mayPrioritySpeak();
    audio_.setPriorityAllowed(allowed);
    audio_.setPriorityButton(allowed && priority_->isDown());
    if (priority_->isHidden() == allowed) {
        priority_->setVisible(allowed);
        fitButtons();
    }
    priority_->setToolTip(
        priorityKey_.isEmpty()
            ? tr("Hold to speak with priority: everyone in the channel hears you, and the others turned down")
            : tr("Hold this or %1 to speak with priority: everyone in the channel hears you, and the others "
                 "turned down",
                 "a key")
                  .arg(priorityKey_));
}

/// Names of those who would hear us.
QString ServerPage::whisperTargets() const {
    const auto& users = connection_.server().users;
    QStringList names;
    for (const auto id : connection_.whisperUsers())
        if (const auto user = users.find(id); user != users.end())
            names << QString::fromStdString(user->second.nickname);
    for (const auto id : connection_.whisperChannels())
        names << tr("everyone in %1").arg(channelPath(id));
    return names.join(QStringLiteral(", "));
}

void ServerPage::updateWhisper() {
    // Also covers a button that disappears while it is held.
    audio_.setWhisperButton(connection_.state() == Connection::State::Online && whisperButton_->isDown());
    const bool held = audio_.whisperHeld();
    const auto targets = whisperTargets();
    QString text;
    if (!held)
        text = whisperKey_.isEmpty() ? tr("Whisper to %1").arg(targets)
                                     : tr("Hold %1 to whisper to %2", "a key, people").arg(whisperKey_, targets);
    else if (targets.isEmpty())
        text = tr("Nobody hears you. Choose with a right click whom to whisper to.");
    else if (connection_.muted() || connection_.deafened())
        text = tr("Nobody hears you, your microphone is off.");
    else
        text = tr("Only %1 can hear you").arg(targets);
    if (whisperText_->text() != text)
        whisperText_->setText(text);
    const bool warn = held && (targets.isEmpty() || connection_.muted() || connection_.deafened());
    auto colors = palette();
    if (held)
        colors.setColor(QPalette::WindowText, warn ? warningColor() : whisperColor());
    if (whisperText_->palette() != colors)
        whisperText_->setPalette(colors);
    whisperButton_->setEnabled(!targets.isEmpty() || held);
    whisperBar_->setVisible(!targets.isEmpty() || held);
}

QString ServerPage::unheardText() { return tr("Nobody hears you, your microphone is off."); }

void ServerPage::updateHint() {
    const bool whispered = !whisperer_.isEmpty();
    const auto text = whispered  ? tr("%1 is whispering to you").arg(whisperer_)
                      : unheard_ ? unheardText()
                                 : transmitHint_;
    if (hint_->text() == text)
        return;
    hint_->setText(text);
    auto colors = palette();
    if (whispered)
        colors.setColor(QPalette::WindowText, whisperColor());
    else if (unheard_)
        colors.setColor(QPalette::WindowText, warningColor());
    hint_->setPalette(colors);
}

void ServerPage::setSharedSource(const QString& what, bool window) {
    // Titles of windows may be long; the start is what tells them apart.
    const auto name = what.size() > 60 ? what.left(57) + QStringLiteral("…") : what;
    shared_ = name.isEmpty() ? QString{} : window ? tr("the window “%1”").arg(name) : name;
    updateSharing();
}

void ServerPage::updateSharing() {
    const bool sharing = connection_.sharing();
    if (!sharing)
        shared_.clear();
    const auto& users = connection_.server().users;
    QStringList names;
    for (const auto id : connection_.watchers())
        if (const auto user = users.find(id); user != users.end())
            names << QString::fromStdString(user->second.nickname);
    const auto what = shared_.isEmpty() ? tr("your screen") : shared_;
    shareText_->setText(names.isEmpty()
                            ? tr("You are sharing %1. Nobody is watching.").arg(what)
                            : tr("You are sharing %1. Watching: %2").arg(what, names.join(QStringLiteral(", "))));
    auto colors = palette();
    colors.setColor(QPalette::WindowText, warningColor());
    shareText_->setPalette(colors);
    shareBar_->setVisible(sharing);
    share_->setVisible(connection_.screensSupported());
    share_->setEnabled(sharing || connection_.mayShare());
    share_->setIcon(icon(QStringLiteral("screen"),
                         sharing ? warningColor() : palette().color(QPalette::ButtonText)));
    share_->setToolTip(sharing ? tr("Stop sharing") : tr("Show your screen to the others in this channel"));
    if (sharing && !shareTimer_.isActive())
        shareTimer_.start();
    else if (!sharing)
        shareTimer_.stop();
    updateShareCodec();
}

void ServerPage::updateCamera() {
    const bool on = connection_.cameraOn();
    camera_->parentWidget()->setVisible(connection_.camerasSupported());  // With its arrow.
    camera_->setEnabled(on || connection_.mayShowCamera());
    camera_->setIcon(icon(QStringLiteral("camera"), on ? warningColor() : palette().color(QPalette::ButtonText)));
    const auto watchers = static_cast<int>(connection_.cameraWatchers().size());
    camera_->setToolTip(on ? tr("Turn your camera off. %n watching.\nRight click to choose the camera or turn the picture.",
                                nullptr, watchers)
                           : tr("Show your camera to the others in this channel.\n"
                                "Right click to choose the camera or turn the picture."));
}

void ServerPage::updateLink() {
    const auto quality = stats_.quality();
    const auto color = quality == LinkQuality::Poor   ? warningColor()
                       : quality == LinkQuality::Fair ? cautionColor()
                       : quality == LinkQuality::Good ? speakingColor()
                                                      : palette().color(QPalette::ButtonText);
    link_->setIcon(icon(QStringLiteral("signal"), color));
    link_->setToolTip(tr("Ping: %1\nPacket loss: %2 incoming, %3 outgoing\nClick for the connection status")
                          .arg(ConnectionStatus::pingText(stats_.ping()),
                               ConnectionStatus::lossText(stats_.lossIn()),
                               ConnectionStatus::lossText(stats_.lossOut())));
}

void ServerPage::updateShareCodec() {
    const auto stats = connection_.screen().stats();
    if (!connection_.sharing() || stats.encoder.empty()) {
        shareCodec_->clear();
        shareCodec_->setToolTip({});
        return;
    }
    const bool h264 = stats.codec == VideoCodec::H264;
    shareCodec_->setText(h264 ? tr("H.264 (graphics card)") : tr("VP9 (processor)"));
    shareCodec_->setToolTip(h264 ? tr("Encoded by %1").arg(QString::fromStdString(stats.encoder))
                                 : tr("Encoded on the processor. The graphics card is used only when everybody "
                                      "watching can show its pictures and it is allowed in the settings."));
}

void ServerPage::log(const QString& text) {
    chat_->addEvent(text);
}

void ServerPage::showAttention() { chat_->showAttention(); }

void ServerPage::clear() {
    chat_->clear();
    collapsed_.clear();
    whisperer_.clear();
    unheard_ = false;
    updateHint();
}

void ServerPage::changeEvent(QEvent* event) {
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::FontChange)
        dress();
    if (event->type() == QEvent::PaletteChange)
        updateState();
    // The style sheet, which decides how much room buttons take, comes after the colors.
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange)
        fitButtons();
    QWidget::changeEvent(event);
}

void ServerPage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    fitButtons();
    const auto wanted = width() >= kWideFrom ? Qt::Horizontal : Qt::Vertical;
    if (parts_->orientation() != wanted) {
        const bool wide = wanted == Qt::Horizontal;
        parts_->setOrientation(wanted);
        parts_->setStretchFactor(0, wide ? 0 : 3);
        parts_->setStretchFactor(1, wide ? 1 : 2);
        parts_->setSizes(wide ? QList<int>{320, width() - 320} : QList<int>{height() * 3 / 5, height() * 2 / 5});
        dress();
    }
    // At once, or for a moment the window would show the buttons squeezed into the room they had before.
    for (const auto& [button, arrow] : arrows_)
        button->parentWidget()->layout()->activate();
    footer_->layout()->activate();
    layout()->activate();
}

void ServerPage::showEvent(QShowEvent* event) {
    dress();  // With a style sheet in place from the start, the fonts set before are gone.
    QWidget::showEvent(event);
}

void ServerPage::dress() {
    const bool wide = parts_->orientation() == Qt::Horizontal;
    auto font = QApplication::font();
    font.setPointSizeF(font.pointSizeF() * 1.4);
    font.setWeight(QFont::DemiBold);
    title_->setFont(font);
    font = QApplication::font();
    font.setWeight(QFont::DemiBold);
    own_->setFont(font);
    own_->setVisible(wide);
    sharing_->setDirection(wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
}

void ServerPage::fitButtons() {
    // Qt leaves hardly any room between symbol and text.
    const auto spaced = [](const QString& caption) { return QStringLiteral(" ") + caption; };
    // Works out how wide a button is with the longest of its texts, or without any. Trying it out would
    // resize the button at once, and move its symbol out of sight until the next layout.
    const auto widthOf = [&](QPushButton* button, bool texts) {
        const auto metrics = button->fontMetrics();
        const auto measure = [&](const QString& text) {
            return text.isEmpty() ? 0 : metrics.size(Qt::TextShowMnemonic, text).width();
        };
        int widest = 0;
        if (texts)
            for (const auto& caption : captions_.at(button))
                widest = std::max(widest, measure(spaced(caption)));
        return button->sizeHint().width() - measure(button->text()) + widest;
    };
    // `beside`: with name and hint next to the buttons, and not above them.
    const auto fits = [&](bool beside, bool texts, bool arrows, int spacing) {
        const auto around = layout()->contentsMargins() + footer_->layout()->contentsMargins();
        int free = width() - around.left() - around.right();
        for (const auto& [button, captions] : captions_) {
            const auto arrow = arrows_.find(button);
            const bool joined = arrow != arrows_.end();
            if (joined ? button->parentWidget()->isHidden() : button->isHidden())
                continue;
            free -= widthOf(button, texts) + spacing;
            if (joined && arrows)
                free -= arrow->second->sizeHint().width();
        }
        if (beside) {  // The same for every state, or the buttons would jump when a warning comes.
            const auto metrics = hint_->fontMetrics();
            free -= std::max(metrics.horizontalAdvance(transmitHint_), metrics.horizontalAdvance(unheardText())) + spacing;
        }
        return free >= 0;
    };
    // Texts may move the buttons to a row of their own. Without room there either, all texts go, and in
    // the narrowest window the arrows: a right click does the same.
    const bool wide = width() >= kWideFrom;
    bool beside = false, texts = false;
    if (buttonTexts_) {
        beside = wide && fits(true, true, true, 6);
        texts = beside || fits(false, true, true, 6);
    }
    if (!texts)
        beside = wide && fits(true, false, true, 3);
    for (const auto& [button, captions] : captions_) {
        const auto text = texts && !captions.isEmpty() ? spaced(captions.first()) : QString{};
        if (button->text() != text) {
            const auto shortcut = button->shortcut();
            button->setText(text);
            button->setShortcut(shortcut);  // Changing the text removes it.
        }
        // Turning off the microphone must not move the others.
        button->setMinimumWidth(texts ? widthOf(button, true) : 0);
    }
    bottom_->setDirection(beside ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    bottom_->setStretch(0, beside ? 1 : 0);
    const int spacing = texts ? 6 : 3;
    controls_->setSpacing(spacing);
    const bool arrows = texts || fits(beside, false, true, spacing);
    for (const auto& [button, arrow] : arrows_) {
        if (arrow->isHidden() != arrows)
            continue;
        arrow->setVisible(arrows);
        button->setProperty("joined", arrows);
        restyle(button);
    }
}

void ServerPage::updateState() {
    const auto state = connection_.state();
    const bool online = state == Connection::State::Online;
    const auto* self = connection_.self();
    const bool mutedByModerator = online && self && self->silenced;
    const bool silenced =
        online && self && !connection_.can(permission::kSpeak, self->channelId);
    title_->setText(QString::fromStdString(connection_.server().serverName));
    own_->setText(self ? QString::fromStdString(self->nickname) : QString{});
    status_->setText(state == Connection::State::Reconnecting ? tr("Connection lost, trying again…")
                     : online && !connection_.voiceReady()    ? tr("Connecting voice…")
                     : mutedByModerator                       ? tr("A moderator muted you. Others cannot hear you.")
                     : silenced                               ? tr("You cannot speak in this channel")
                                                              : QString{});
    status_->setVisible(!status_->text().isEmpty());
    tree_->setEnabled(online);

    const bool muted = connection_.muted(), deafened = connection_.deafened();
    const auto normal = palette().color(QPalette::ButtonText);
    const auto update = [&](QPushButton* button, bool off, const QString& name, const QString& whenOn,
                            const QString& whenOff, const QKeySequence& shortcut) {
        button->setIcon(icon(off ? name + QStringLiteral("-off") : name, off ? warningColor() : normal));
        captions_[button] = off ? QStringList{whenOff, whenOn} : QStringList{whenOn, whenOff};
        button->setAccessibleName(captions_[button].first());
        button->setShortcut(shortcut);
        if (button->property("off").toBool() != off)
            for (auto* part : {button, arrows_.at(button)}) {
                part->setProperty("off", off);
                restyle(part);
            }
    };
    update(microphone_, muted || deafened, QStringLiteral("microphone"),
           tr("Microphone on"), tr("Microphone off"), Qt::CTRL | Qt::Key_M);
    update(sound_, deafened, QStringLiteral("headphones"), tr("Sound on"), tr("Sound off"), Qt::CTRL | Qt::Key_D);
    microphone_->setToolTip(tr("Turn the microphone on or off (%1)\nRight click for the device and its volume.")
                                .arg(microphone_->shortcut().toString(QKeySequence::NativeText)));
    sound_->setToolTip(tr("Turn all sound on or off (%1)\nRight click for the device and its volume.")
                           .arg(sound_->shortcut().toString(QKeySequence::NativeText)));
    settings_->setIcon(icon(QStringLiteral("settings"), normal));
    link_->setVisible(online);
    updateLink();
    disconnect_->setIcon(icon(QStringLiteral("disconnect"), warningColor()));

    whisperButton_->setIcon(icon(QStringLiteral("whisper"), normal));
    priority_->setIcon(icon(QStringLiteral("megaphone"), normal));
    updateWhisper();
    updatePriority();
    updateSharing();
    updateCamera();
    fitButtons();

    if (online)
        speakingTimer_.start();
    else
        speakingTimer_.stop();
    treeTimer_.start();
}

void ServerPage::rebuildTree() {
    const auto& server = connection_.server();
    const auto* self = connection_.self();
    const auto* current = tree_->currentItem();
    const int currentType = current ? current->type() : 0;
    const auto currentId = current ? current->data(0, kIdRole).toUInt() : 0;
    std::set<std::pair<int, std::uint32_t>> selected;
    for (const auto* item : tree_->selectedItems())
        selected.emplace(item->type(), item->data(0, kIdRole).toUInt());
    const auto restore = [&](QTreeWidgetItem* item, std::uint32_t id) {
        // Left to itself, Qt would look at the keys held just now to decide what gets selected.
        if (item->type() == currentType && id == currentId)
            tree_->setCurrentItem(item, 0, QItemSelectionModel::NoUpdate);
        if (selected.contains({item->type(), id}))
            item->setSelected(true);
    };

    // Nobody clicked: what is folded stays folded, and the list stays where it was scrolled to.
    const QSignalBlocker quiet{tree_};
    const bool follows = tree_->hasAutoScroll();
    tree_->setAutoScroll(false);
    const int scrolled = tree_->verticalScrollBar()->value();
    static_cast<ChannelTree*>(tree_)->forgetTarget();
    tree_->clear();
    // Several can only be moved, so selecting them is for those who may.
    const bool moves = std::ranges::any_of(
        server.channels, [&](const auto& channel) { return connection_.can(permission::kMoveUsers, channel.first); });
    tree_->setSelectionMode(moves ? QAbstractItemView::ExtendedSelection : QAbstractItemView::SingleSelection);
    userItems_.clear();
    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    qsizetype most = 0;  // Symbols next to one name.
    int screenWidth = 0;
    // Once for all, as finding the channels in a single one looks at every channel.
    auto channels = server.channelTree();
    const auto add = [&](const auto& self_, QTreeWidgetItem* parent, std::uint32_t id) -> void {
        const auto& info = server.channels.at(id);
        auto* channel = new QTreeWidgetItem{parent, kChannel};
        channel->setFlags(channel->flags() & ~Qt::ItemIsDragEnabled);
        const bool here = self && self->channelId == id;
        const bool may = connection_.state() != Connection::State::Online || connection_.can(permission::kJoin, id);
        const bool locked = connection_.locked(id);
        const bool open = may || (info.password && here);
        channel->setText(0, QString::fromStdString(info.name));
        channel->setData(0, kIdRole, id);
        const auto look = !open ? QStringLiteral("lock") : info.afk ? QStringLiteral("away") : QStringLiteral("channel");
        if (const auto picture = connection_.iconOf(info); !picture.isNull())
            channel->setIcon(0, pictureIcon(picture, !open));
        else
            channel->setIcon(0, icon(look, palette().color(open ? QPalette::Text : QPalette::PlaceholderText)));
        channel->setData(0, kOwnRole, here);
        QStringList tips;
        if (info.temporary)
            tips << tr("Disappears when nobody is in it any more");
        else if (open && info.afk)
            tips << tr("Whoever is away is moved here");
        if (info.password)
            tips << (locked ? tr("Double-click to enter with the password") : tr("This channel has a password"));
        channel->setToolTip(0, tips.join(u'\n'));
        auto font = channel->font(0);
        font.setWeight(QFont::DemiBold);
        font.setItalic(info.temporary);
        channel->setFont(0, font);
        restore(channel, id);

        // People in a channel are listed by name, as people expect, not by arrival.
        std::vector<std::pair<QString, std::uint32_t>> people;
        for (const auto& [userId, user] : server.users)
            if (user.channelId == id)
                people.emplace_back(QString::fromStdString(user.nickname), userId);
        std::ranges::sort(people, [&](const auto& a, const auto& b) {
            const int order = compareNames(collator, a.first, b.first);
            return order != 0 ? order < 0 : a.second < b.second;
        });
        const auto state = locked ? tr("password") : !open ? tr("no access") : here ? tr("you are here") : QString{};
        const auto count = people.empty() ? QString{} : QString::number(people.size());
        const auto both = [](const QString& a, const QString& b, const QString& between) {
            return a.isEmpty() || b.isEmpty() ? a + b : a + between + b;
        };
        channel->setData(0, kNoteRole, both(state, count, QStringLiteral(" · ")));
        // The number alone says nothing to a screen reader.
        channel->setData(0, Qt::AccessibleDescriptionRole,
                         both(state, people.empty() ? QString{} : tr("%n in this channel", nullptr, static_cast<int>(people.size())),
                              QStringLiteral(", ")));
        for (const auto& [name, userId] : people) {
            const auto& user = server.users.at(userId);
            auto* item = new QTreeWidgetItem{channel, kUser};
            item->setData(0, kIdRole, userId);
            // Dragged onto another channel by whoever may move them.
            auto flags = item->flags() & ~(Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
            if (connection_.can(permission::kMoveUsers, id))
                flags |= Qt::ItemIsDragEnabled;
            item->setFlags(flags);
            userItems_.insert(userId, item);
            updateUserItem(item, user, Voice::Silent);
            // Names can repeat; the fingerprint of the profile tells people apart.
            if (!user.fingerprint.empty())
                item->setToolTip(0, Qt::convertFromPlainText(
                    tr("Profile %1").arg(QString::fromStdString(user.fingerprint))));
            if (user.sharing) {
                const bool button = connection_.mayWatch(user);
                item->setData(0, kWatchRole, button);
                screenWidth = std::max(screenWidth, button ? watchButtonWidth(tree_->font()) : 30);
                if (!button)
                    item->setIcon(kScreenColumn, icon(QStringLiteral("screen"), speakingColor()));
                const auto text = self && self->sessionId == userId ? tr("Others can watch your screen")
                                  : connection_.mayWatch(user)      ? tr("Watch screen")
                                                                    : tr("Shares a screen in another channel");
                item->setToolTip(kScreenColumn, text);
                item->setData(kScreenColumn, Qt::AccessibleTextRole, text);
            }
            if (user.camera) {
                item->setIcon(kCameraColumn, icon(QStringLiteral("camera"), speakingColor()));
                const auto text = self && self->sessionId == userId ? tr("Others can see your camera")
                                  : connection_.mayWatchCamera(user) ? tr("See the cameras")
                                                                     : tr("Has the camera on in another channel");
                item->setToolTip(kCameraColumn, text);
                item->setData(kCameraColumn, Qt::AccessibleTextRole, text);
            }
            QVariantList badges;
            QStringList names;
            // Unless the picture of their group says so.
            if (user.admin && std::ranges::none_of(user.badges, &Badge::admin)) {
                badges << icon(QStringLiteral("admin"), cautionColor());
                names << tr("Administrator");
            }
            for (const auto& badge : user.badges) {
                // Until the picture is there, which takes a moment.
                const auto picture = connection_.iconOf(badge);
                if (picture.isNull())
                    continue;
                if (badges.size() < kMaxBadges)
                    badges << pictureIcon(picture, false);
                names << QString::fromStdString(badge.name);
            }
            if (!badges.isEmpty()) {
                most = std::max(most, badges.size());
                item->setData(kBadgeColumn, kBadgesRole, badges);
                item->setData(kBadgeColumn, kBadgeNamesRole, names);
                item->setData(kBadgeColumn, Qt::AccessibleTextRole, names.join(QStringLiteral(", ")));
            }
            restore(item, userId);
        }
        for (const auto inside : channels[id])
            self_(self_, channel, inside);
        channel->setExpanded(!collapsed_.contains(id));
    };
    for (const auto id : channels[std::nullopt])
        add(add, tree_->invisibleRootItem(), id);
    tree_->setColumnHidden(kScreenColumn, screenWidth == 0);
    if (screenWidth > 0)
        tree_->header()->resizeSection(kScreenColumn, screenWidth);
    tree_->setColumnHidden(kBadgeColumn, most == 0);
    if (most > 0)
        tree_->header()->resizeSection(kBadgeColumn, static_cast<int>(most) * kBadgeStep + 8);
    tree_->doItemsLayout();  // Before that, there is nothing to scroll.
    tree_->verticalScrollBar()->setValue(scrolled);
    tree_->setAutoScroll(follows);
    updateSpeaking();
}

void ServerPage::updateSpeaking() {
    QHash<std::uint32_t, Voice> voices;
    const auto& server = connection_.server();
    QStringList whisperers;
    for (const auto& speaker : audio_.engine().speakers()) {
        // We do not hear them, so neither do we show them speaking.
        if (const auto user = server.users.find(speaker.sessionId);
            user != server.users.end() && connection_.mutedForMe(user->second))
            continue;
        voices.insert(speaker.sessionId, speaker.whispering ? Voice::Whispering
                                         : speaker.priority ? Voice::Priority
                                                            : Voice::Speaking);
        const auto user = server.users.find(speaker.sessionId);
        if (speaker.whispering && user != server.users.end())
            whisperers << QString::fromStdString(user->second.nickname);
    }
    if (!whisperers.isEmpty()) {
        whisperer_ = whisperers.join(QStringLiteral(", "));
        whisperedAt_.start();
    } else if (!whisperer_.isEmpty() && whisperedAt_.hasExpired(kWhispererMs)) {
        whisperer_.clear();
    }
    const bool off = connection_.muted() || connection_.deafened();
    if (off && audio_.engine().talkingWhileMuted() && connection_.state() == Connection::State::Online) {
        unheard_ = true;
        unheardAt_.start();
    } else if (!off || (unheard_ && unheardAt_.hasExpired(kUnheardMs))) {
        unheard_ = false;
    }
    updateHint();
    updateWhisper();
    if (audio_.engine().transmitting() && connection_.voiceReady())
        voices.insert(server.ownSessionId, audio_.engine().whispering()         ? Voice::Whispering
                                           : audio_.engine().prioritySpeaking() ? Voice::Priority
                                                                                : Voice::Speaking);
    for (auto it = userItems_.cbegin(); it != userItems_.cend(); ++it)
        if (const auto user = server.users.find(it.key()); user != server.users.end())
            updateUserItem(it.value(), user->second, voices.value(it.key(), Voice::Silent));
}

void ServerPage::updateUserItem(QTreeWidgetItem* item, const User& user, Voice voice) {
    const auto look = user.silenced   ? QStringLiteral("microphone-off")
                      : connection_.mutedForMe(user) ? QStringLiteral("speaker-off")
                      : user.away     ? QStringLiteral("away")
                      : user.deafened ? QStringLiteral("headphones-off")
                      : user.muted  ? QStringLiteral("microphone-off")
                      : voice == Voice::Whispering ? QStringLiteral("whisper")
                      : voice == Voice::Priority   ? QStringLiteral("megaphone")
                      : voice == Voice::Speaking   ? QStringLiteral("speaking")
                      : user.bot                   ? QStringLiteral("bot")
                                                   : QStringLiteral("user");
    if (item->data(0, kLookRole).toString() == look)
        return;
    item->setData(0, kLookRole, look);
    const bool speaking = look == QStringLiteral("speaking") || look == QStringLiteral("megaphone");
    const auto color = speaking                           ? speakingColor()
                       : look == QStringLiteral("whisper") ? whisperColor()
                       : look == QStringLiteral("user") || look == QStringLiteral("away") ||
                               look == QStringLiteral("bot")
                           ? palette().color(QPalette::PlaceholderText)
                                                          : warningColor();
    item->setIcon(0, icon(look, color));
    const bool heard = speaking || look == QStringLiteral("whisper");
    auto font = item->font(0);
    font.setWeight(heard ? QFont::DemiBold : QFont::Normal);
    item->setFont(0, font);
    item->setForeground(0, heard ? QBrush{color} : QBrush{});

    const auto name = QString::fromStdString(user.nickname);
    item->setText(0, user.sessionId == connection_.server().ownSessionId ? tr("%1 (you)").arg(name)
                     : user.bot                                        ? tr("%1 (bot)").arg(name)
                                                                       : name);
    // Icons alone say nothing to a screen reader.
    item->setData(0, Qt::AccessibleDescriptionRole,
                  user.silenced ? tr("muted by a moderator") : connection_.mutedForMe(user) ? tr("muted for you") : user.away ? tr("away") : user.deafened ? tr("sound off") : user.muted ? tr("microphone off")
                  : voice == Voice::Whispering ? tr("whispering")
                  : voice == Voice::Priority   ? tr("speaking with priority")
                  : voice == Voice::Speaking   ? tr("speaking")
                                               : QString{});
}

void ServerPage::joinSelected(QTreeWidgetItem* item) {
    if (!item)
        return;
    const auto id = item->data(0, kIdRole).toUInt();
    const auto& server = connection_.server();
    if (item->type() == kChannel)
        connection_.join(id);
    else if (const auto user = server.users.find(id);
             user != server.users.end() && id != server.ownSessionId)
        chat_->openConversation(user->second);
}

void ServerPage::fillMenu(QMenu& menu, const QTreeWidgetItem* item) {
    const auto& server = connection_.server();
    const auto id = item ? item->data(0, kIdRole).toUInt() : 0;
    if (item && item->type() == kUser) {
        if (const auto people = static_cast<ChannelTree*>(tree_)->selectedPeople(); people.size() > 1 && item->isSelected()) {
            addMoves(menu, people);
        } else if (id == server.ownSessionId) {
            auto* away = menu.addAction(tr("I am away"));
            away->setCheckable(true);
            away->setChecked(connection_.away());
            connect(away, &QAction::toggled, this, &ServerPage::awayRequested);
        } else if (const auto it = server.users.find(id); it != server.users.end()) {
            fillUserMenu(menu, it->second);
        }
        return;
    }
    if (item)
        fillChannelMenu(menu, id);
    if (mayCreatePermanent({}) || mayCreateTemporary({}))
        connect(menu.addAction(tr("Create channel…")), &QAction::triggered, this,
                [this] { askForChannel({}); });
    if (connection_.state() == Connection::State::Online)
        connect(menu.addAction(tr("Copy invitation link")), &QAction::triggered, this, &ServerPage::copyInvitation);
}

void ServerPage::copyInvitation() {
    QGuiApplication::clipboard()->setText(connection_.invitation());
    log(connection_.isLocal()
            ? tr("The invitation link is copied, but works only on this computer. To invite others, connect "
                 "with the address they use.")
            : tr("The invitation link is copied. Send it to others: a click on it brings them to this server."));
}

bool ServerPage::mayCreatePermanent(std::optional<std::uint32_t> parent) const {
    return parent ? connection_.can(permission::kManageChannels, *parent)
                  : connection_.can(permission::kManageChannels);
}

bool ServerPage::mayCreateTemporary(std::optional<std::uint32_t> parent) const {
    return connection_.can(permission::kCreateTemporaryChannels) &&
           (!parent || connection_.can(permission::kJoin, *parent));
}

void ServerPage::fillChannelMenu(QMenu& menu, std::uint32_t id) {
    auto* join = menu.addAction(connection_.needsPassword(id) ? tr("Join channel…") : tr("Join channel"));
    join->setEnabled(connection_.can(permission::kJoin, id) || connection_.locked(id));
    connect(join, &QAction::triggered, this, [this, id] { connection_.join(id); });
    if (connection_.can(permission::kWhisper, id)) {
        auto* whisper = menu.addAction(tr("Whisper to this channel"));
        whisper->setCheckable(true);
        whisper->setChecked(connection_.whisperChannels().contains(id));
        connect(whisper, &QAction::toggled, this,
                [this, id](bool chosen) { connection_.setWhisperToChannel(id, chosen); });
    }
    const auto& channels = connection_.server().channels;
    const auto channel = channels.find(id);
    if (channel != channels.end() && !channel->second.temporary &&
        (mayCreatePermanent(id) || mayCreateTemporary(id)))
        connect(menu.addAction(tr("Create subchannel…")), &QAction::triggered, this,
                [this, id] { askForChannel(id); });
    // Users arrive in the first channel, which therefore has to stay.
    if (channels.empty() || channels.begin()->first == id ||
        !connection_.can(permission::kManageChannels, id))
        return;
    connect(menu.addAction(tr("Delete channel…")), &QAction::triggered, this, [this, id] {
        QMessageBox question{QMessageBox::Question, tr("Delete channel"),
                             (connection_.server().channelsIn(id).empty()
                                  ? tr("Delete the channel “%1”? People in it are moved to the first channel.")
                                  : tr("Delete the channel “%1” and all its subchannels? People in "
                                       "them are moved to the first channel."))
                                 .arg(channelName(id)),
                             QMessageBox::Cancel, this};
        question.setTextFormat(Qt::PlainText);
        question.button(QMessageBox::Cancel)->setText(tr("Cancel"));
        const auto* confirm = question.addButton(tr("Delete"), QMessageBox::DestructiveRole);
        question.exec();
        if (question.clickedButton() == confirm)
            connection_.deleteChannel(id);
    });
}

void ServerPage::fillUserMenu(QMenu& menu, const User& user) {
    if (connection_.isWatching(user.sessionId))
        connect(menu.addAction(tr("Stop watching the screen")), &QAction::triggered, this,
                [this, id = user.sessionId] { connection_.stopWatching(id); });
    else if (connection_.mayWatch(user))
        connect(menu.addAction(tr("Watch screen")), &QAction::triggered, this,
                [this, id = user.sessionId] { connection_.watch(id); });
    MenuParts::addVolume(menu, connection_.volumeOf(user),
                         [this, user](int percent) { connection_.setVolumeOf(user, percent); });
    auto* mute = menu.addAction(tr("Mute for me"));
    mute->setCheckable(true);
    mute->setChecked(connection_.mutedForMe(user));
    connect(mute, &QAction::toggled, this, [this, user](bool muted) {
        connection_.setMutedForMe(user, muted);
        updateSpeaking();
    });
    menu.addSeparator();

    auto* write = menu.addAction(tr("Write message"));
    write->setEnabled(connection_.can(permission::kWrite));
    connect(write, &QAction::triggered, this, [this, user] { chat_->openConversation(user); });

    if (connection_.can(permission::kWhisper)) {
        auto* whisper = menu.addAction(tr("Whisper to this person"));
        whisper->setCheckable(true);
        whisper->setChecked(connection_.whisperUsers().contains(user.sessionId));
        connect(whisper, &QAction::toggled, this, [this, id = user.sessionId](bool chosen) {
            connection_.setWhisperToUser(id, chosen);
        });
    }

    addMoves(menu, {user.sessionId});
    if (connection_.can(permission::kMuteUsers))
        connect(menu.addAction(user.silenced ? tr("Let speak again") : tr("Mute for everyone")),
                &QAction::triggered, this, [this, user] { connection_.muteUser(user, !user.silenced); });
    if (connection_.can(permission::kKick))
        connect(menu.addAction(tr("Remove from server…")), &QAction::triggered, this,
                [this, user] { askToKick(user); });
    if (connection_.can(permission::kBan))
        connect(menu.addAction(tr("Ban…")), &QAction::triggered, this,
                [this, user] { askToBan(user); });
}

void ServerPage::addMoves(QMenu& menu, const std::vector<std::uint32_t>& sessions) {
    auto* targets = new QMenu{
        sessions.size() > 1 ? tr("Move %n people to", nullptr, static_cast<int>(sessions.size())) : tr("Move to"), &menu};
    for (const auto& [id, channel] : connection_.server().channels) {
        const auto people = movable(sessions, id);
        if (people.empty())
            continue;
        // An ampersand would underline the next letter.
        const auto name = channelPath(id).replace(u'&', QStringLiteral("&&"));
        connect(targets->addAction(name), &QAction::triggered, this,
                [this, people, id = id] { connection_.move(people, id); });
    }
    if (!targets->isEmpty())
        menu.addMenu(targets);
}

std::vector<User> ServerPage::movable(const std::vector<std::uint32_t>& sessions, std::uint32_t channel) const {
    std::vector<User> people;
    if (connection_.state() != Connection::State::Online || !connection_.can(permission::kMoveUsers, channel))
        return people;
    const auto& users = connection_.server().users;
    for (const auto session : sessions)
        if (const auto user = users.find(session); user != users.end() && user->second.channelId != channel &&
                                                   connection_.can(permission::kMoveUsers, user->second.channelId))
            people.push_back(user->second);
    return people;
}

void ServerPage::askForChannel(std::optional<std::uint32_t> parent) {
    Question question{this,
                      parent ? tr("Create subchannel in %1").arg(channelName(*parent))
                             : tr("Create channel"),
                      tr("Create")};
    auto* name = new QLineEdit;
    name->setMaxLength(32);
    question.form->addRow(tr("Name"), name);
    const bool mayKeep = mayCreatePermanent(parent);
    const bool mayPass = mayCreateTemporary(parent);
    auto* keep = new QCheckBox{tr("Keep it when nobody is in it")};
    keep->setChecked(!mayPass);
    question.form->addRow(QString{}, keep);
    question.form->setRowVisible(keep, mayKeep && mayPass);
    // Readable, as it is meant to be passed on. Whoever may set one for other channels does it in
    // the web interface.
    auto* password = new QLineEdit;
    password->setObjectName("channelPassword");
    password->setPlaceholderText(tr("Optional, at least 4 characters"));
    password->setToolTip(tr("Whoever wants to join has to enter it. Tell it to those you want in the channel."));
    question.form->addRow(tr("Password"), password);
    const auto update = [&] {
        const bool offered = !keep->isChecked() && connection_.server().temporaryPasswords;
        question.form->setRowVisible(password, offered);
        const auto length = password->text().trimmed().size();
        question.confirm->setEnabled(!name->text().trimmed().isEmpty() &&
                                     (!offered || length == 0 || (length >= 4 && length <= 128)));
    };
    connect(name, &QLineEdit::textChanged, &question, update);
    connect(password, &QLineEdit::textChanged, &question, update);
    connect(keep, &QCheckBox::toggled, &question, update);
    update();
    if (question.exec() == QDialog::Accepted)
        connection_.createChannel(name->text(), !keep->isChecked(), parent,
                                  keep->isChecked() ? QString{} : password->text().trimmed());
}

void ServerPage::askForPassword(std::uint32_t id, Connection::PasswordWanted why) {
    using Why = Connection::PasswordWanted;
    if (!connection_.needsPassword(id))
        return;
    const auto lock = connection_.passwordChannel(id);
    Question question{this, tr("Password of %1").arg(channelName(lock)), tr("Join")};
    if (why != Why::First) {
        auto* hint = new QLabel{why == Why::Wrong ? tr("The password is wrong.") : tr("The password has changed.")};
        auto colors = hint->palette();
        colors.setColor(QPalette::WindowText, warningColor());
        hint->setPalette(colors);
        question.form->addRow(hint);
    }
    auto* password = new QLineEdit;
    password->setEchoMode(QLineEdit::Password);
    question.form->addRow(tr("Password"), password);
    auto* keep = new QCheckBox{tr("Remember password")};
    keep->setToolTip(tr("Kept on this computer, encrypted for your user account."));
    keep->setChecked(why == Why::Wrong && keepPassword_);
    question.form->addRow(QString{}, keep);
    // Temporary channels will be gone by then.
    const auto& channels = connection_.server().channels;
    question.form->setRowVisible(keep, canProtect() && !channels.at(lock).temporary);
    question.confirm->setEnabled(false);
    connect(password, &QLineEdit::textChanged, &question, [&question](const QString& text) {
        question.confirm->setEnabled(!text.trimmed().isEmpty());
    });
    // It must not go to another server, which a link may lead to meanwhile.
    const auto check = [this, id, lock, &question] {
        if (!connection_.needsPassword(id) || connection_.passwordChannel(id) != lock)
            question.reject();
    };
    connect(&connection_, &Connection::stateChanged, &question, check);
    connect(&connection_, &Connection::serverChanged, &question, check);
    if (question.exec() != QDialog::Accepted)
        return;
    keepPassword_ = keep->isChecked();
    // Those of channels never have spaces around them, but what is pasted may.
    connection_.join(id, password->text().trimmed(), keepPassword_);
}

void ServerPage::askToKick(const User& user) {
    Question question{this, tr("Remove %1 from the server").arg(QString::fromStdString(user.nickname)),
                      tr("Remove")};
    auto* reason = new QLineEdit;
    reason->setMaxLength(kMaxReason);
    reason->setPlaceholderText(tr("Optional, shown to the person"));
    question.form->addRow(tr("Reason"), reason);
    if (question.exec() == QDialog::Accepted)
        connection_.kick(user, reason->text());
}

void ServerPage::askToBan(const User& user) {
    Question question{this, tr("Ban %1").arg(QString::fromStdString(user.nickname)), tr("Ban")};
    auto* duration = new QComboBox;
    duration->addItem(tr("1 hour"), 60);
    duration->addItem(tr("1 day"), 24 * 60);
    duration->addItem(tr("1 week"), 7 * 24 * 60);
    duration->addItem(tr("Forever"), 0);
    auto* reason = new QLineEdit;
    reason->setMaxLength(kMaxReason);
    reason->setPlaceholderText(tr("Optional, shown to the person"));
    question.form->addRow(tr("Duration"), duration);
    question.form->addRow(tr("Reason"), reason);
    if (question.exec() != QDialog::Accepted)
        return;
    const auto minutes = duration->currentData().toUInt();
    connection_.ban(user, reason->text(), minutes ? std::optional{minutes} : std::nullopt);
}

QString ServerPage::channelName(std::uint32_t id) const {
    const auto it = connection_.server().channels.find(id);
    return it == connection_.server().channels.end() ? QString{} : QString::fromStdString(it->second.name);
}

QString ServerPage::channelPath(std::uint32_t id) const {
    const auto& channels = connection_.server().channels;
    auto path = channelName(id);
    auto it = channels.find(id);
    for (std::size_t steps = 0; it != channels.end() && it->second.parentId && steps < channels.size(); ++steps) {
        it = channels.find(*it->second.parentId);
        if (it != channels.end())
            path.prepend(QString::fromStdString(it->second.name) + QStringLiteral(" / "));
    }
    return path;
}

}  // namespace openspeak::app

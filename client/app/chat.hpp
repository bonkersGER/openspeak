#pragma once

#include <QImage>
#include <QPixmap>
#include <QPointer>
#include <QTemporaryDir>
#include <QWidget>

#include <memory>
#include <optional>
#include <vector>

#include "app/connection.hpp"

class QLabel;
class QProgressBar;
class QPushButton;
class QTabWidget;
class QTextBrowser;
class QToolButton;
class QVBoxLayout;

namespace openspeak::app {

class MessageInput;

/// Turns a name that somebody else chose into one that can be saved on this system.
/// `inFolder`: names there may begin with a dot, as hidden files on other systems do.
QString safeFileName(const QString& name, bool inFolder = false);

/// Whether a message names somebody: as words of their own, in any case. A name of one or two
/// letters is also part of ordinary sentences, so that one needs an "@" before it.
bool mentions(const QString& text, const QString& nickname);

/// What happens in our channel and what people write, with a tab for every person we
/// write with, and files that are offered and sent. Nothing is kept after the program ends.
class Chat : public QWidget {
    Q_OBJECT

public:
    explicit Chat(Connection& connection, QWidget* parent = nullptr);

    /// Adds something that happened, without author, to the tab of the channel.
    void addEvent(const QString& text);
    void openConversation(const User& user);
    void clear();
    /// Offers files to everyone in the channel or to the person of the current tab.
    void sendFiles(const QStringList& paths);
    /// Opens the tab of what attentionWanted() told last.
    void showAttention();

Q_SIGNALS:
    /// Something came that is meant for us: a private message or file, or one that names us.
    void attentionWanted(const QString& title, const QString& text);

protected:
    void changeEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    /// Something in the log, kept to write it anew when the colors change.
    struct Line {
        enum class Kind { Event, Says };
        Kind kind;
        QString time;
        QString name;  ///< Who, as HTML; empty for events.
        QString html;
        bool own = false;
        bool mention = false;  ///< Names us.
    };

    /// A tab. Every one has its own input, so that nothing half written can end up with
    /// somebody else.
    struct Page {
        QWidget* widget = nullptr;
        QTextBrowser* view = nullptr;
        MessageInput* input = nullptr;
        QToolButton* file = nullptr;
        QToolButton* folder = nullptr;
        QPushButton* submit = nullptr;
        std::vector<Line> lines;
        QString name;
        std::uint32_t sessionId = 0;  ///< 0 while the person is not connected.
        std::optional<std::uint32_t> accountId;
    };

    Page createPage(const QString& name);
    Page& pageFor(const User& user);
    void show(const TextMessage& message);
    void showOffer(const FileOffer& offer);
    void save(std::uint32_t offerId);
    /// Asks before pasted files or a pasted picture go to everybody in the tab.
    void paste(const QStringList& paths);
    void paste(const QImage& image);
    bool askToSend(const QString& what, const QPixmap& preview = {});
    void chooseFiles();
    void chooseFolder();
    /// Whether files can be sent from the current tab, and where they would go.
    bool mayDropFiles() const;
    void updateTransfers();
    Page* currentPage();
    void add(Page& page, Line::Kind kind, const QString& html, const QString& name = {}, bool own = false,
             bool mention = false);
    void wantAttention(const Page& page, const QString& title, const QString& text);
    void write(const Page& page, const Line& line);
    /// Arranges a tab for the theme.
    void dress(const Page& page);
    void setUnread(const QWidget* widget, bool unread);
    void updatePages();
    void send(QWidget* widget);
    /// Why a transfer failed, in the language of the user if it is a usual reason.
    static QString whyFailed(const QString& error);
    /// Puts back what was written last, so that nobody has to type it again.
    void takeBack(const QString& reason);

    Connection& connection_;
    QTabWidget* tabs_;
    /// Pasted pictures, which have to be there for as long as they are offered.
    std::unique_ptr<QTemporaryDir> pasted_;
    QPointer<QWidget> attention_;  ///< The tab of what attentionWanted() told last.
    /// What was written last, and where, until the server has passed it on.
    struct {
        QPointer<QWidget> widget;
        QString text;
    } sent_;
    std::vector<Page> pages_;  ///< In any order, except that the channel comes first.

    /// One for every transfer, in the same order.
    struct Row {
        std::uint64_t id = 0;
        QWidget* widget = nullptr;
        QLabel* label = nullptr;
        QProgressBar* progress = nullptr;
        QPushButton* button = nullptr;
    };
    QWidget* transfers_;
    QVBoxLayout* rowsLayout_;
    QPushButton* clearTransfers_;
    std::vector<Row> rows_;
};

}  // namespace openspeak::app

#include "app/chat.hpp"

#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QToolButton>
#include <QRegularExpression>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBlock>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTime>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/icons.hpp"
#include "app/message_input.hpp"

namespace openspeak::app {
namespace {

constexpr qsizetype kMaxLength = 2000;  // Of the server, in characters.
constexpr int kMaxLines = 1000;
/// Links in the log that save an offered file.
const QString kOfferScheme = QStringLiteral("openspeak-file");

QString escaped(const QString& text) {
    auto html = text.toHtmlEscaped();
    return html.replace(u'\n', QStringLiteral("<br>"));
}

QString tabTitle(const QString& name) {
    // An ampersand would underline the next letter.
    return QString{name}.replace(u'&', QStringLiteral("&&"));
}

/// Other people's text must not be able to add formatting. Only web addresses become
/// links, and always show where they lead.
QString messageHtml(const QString& text) {
    static const QRegularExpression address{QStringLiteral(R"(\bhttps?://[^\s<>"]*[^\s<>".,;:!?')\]])"),
                                            QRegularExpression::CaseInsensitiveOption};
    QString html;
    qsizetype done = 0;
    for (const auto& match : address.globalMatch(text)) {
        const auto link = match.captured().toHtmlEscaped();
        html += escaped(text.sliced(done, match.capturedStart() - done)) +
                QStringLiteral("<a href=\"%1\">%1</a>").arg(link);
        done = match.capturedEnd();
    }
    return html + escaped(text.sliced(done));
}

QString sizeText(std::uint64_t bytes) {
    return QLocale{}.formattedDataSize(static_cast<qint64>(bytes));
}

/// Like 0:42 or 1:05:30.
QString durationText(double seconds) {
    const auto total = static_cast<qint64>(std::ceil(std::max(0.0, seconds)));
    const auto hours = total / 3600, minutes = total / 60 % 60, rest = total % 60;
    return hours > 0 ? QStringLiteral("%1:%2:%3").arg(hours).arg(minutes, 2, 10, QChar{u'0'}).arg(rest, 2, 10, QChar{u'0'})
                     : QStringLiteral("%1:%2").arg(minutes).arg(rest, 2, 10, QChar{u'0'});
}

}  // namespace

QString safeFileName(const QString& name, bool inFolder) {
    QString safe;
    for (const auto c : name) {
        // Invisible marks such as right to left make "x\u202Efdp.exe" look like a PDF: gone.
        if (c.category() == QChar::Other_Format)
            continue;
        safe += c.category() == QChar::Other_Control || QStringLiteral("<>:\"/\\|?*").contains(c) ? u'_' : c;
    }
    // Windows drops dots and spaces at the end, and some names are devices.
    while (safe.endsWith(u'.') || safe.endsWith(u' '))
        safe.chop(1);
    safe = safe.trimmed();
    // Also COM¹ to COM³ and LPT¹ to LPT³ with superscript digits, and the consoles.
    static const QRegularExpression device{
        QStringLiteral(R"(^(con|prn|aux|nul|(com|lpt)[\d\x{B9}\x{B2}\x{B3}]|conin\$|conout\$)(\..*)?$)"),
        QRegularExpression::CaseInsensitiveOption};
    if (device.match(safe).hasMatch())
        safe.prepend(u'_');
    return safe.isEmpty() || (safe.startsWith(u'.') && !inFolder) ? QStringLiteral("file") + safe : safe;
}

bool mentions(const QString& text, const QString& nickname) {
    if (nickname.isEmpty())
        return false;
    const bool needsSign = nickname.size() < 3;
    const auto inWord = [&](qsizetype i) { return i >= 0 && i < text.size() && text[i].isLetterOrNumber(); };
    for (qsizetype at = 0; (at = text.indexOf(nickname, at, Qt::CaseInsensitive)) >= 0; ++at)
        if (!inWord(at - 1) && !inWord(at + nickname.size()) && (!needsSign || (at > 0 && text[at - 1] == u'@')))
            return true;
    return false;
}

Chat::Chat(Connection& connection, QWidget* parent)
    : QWidget{parent}, connection_{connection}, tabs_{new QTabWidget} {
    setAttribute(Qt::WA_StyledBackground);
    tabs_->setObjectName("conversations");
    tabs_->setDocumentMode(true);
    tabs_->setTabsClosable(true);
    tabs_->setElideMode(Qt::ElideRight);
    transfers_ = new QWidget;
    transfers_->setObjectName("transfers");
    auto* transfersLayout = new QVBoxLayout{transfers_};
    transfersLayout->setContentsMargins(0, 4, 0, 0);
    rowsLayout_ = new QVBoxLayout;
    rowsLayout_->setSpacing(2);
    transfersLayout->addLayout(rowsLayout_);
    clearTransfers_ = new QPushButton{tr("Remove finished")};
    clearTransfers_->setObjectName("clearTransfers");
    transfersLayout->addWidget(clearTransfers_, 0, Qt::AlignRight);
    connect(clearTransfers_, &QPushButton::clicked, &connection_, &Connection::clearTransfers);

    auto* layout = new QVBoxLayout{this};
    layout->setContentsMargins({});
    layout->addWidget(tabs_, 1);
    layout->addWidget(transfers_);
    setAcceptDrops(true);

    pages_.push_back(createPage(tr("Channel")));
    pages_.front().view->setObjectName("log");
    pages_.front().input->setObjectName("message");
    // The channel cannot be closed.
    for (const auto side : {QTabBar::LeftSide, QTabBar::RightSide})
        tabs_->tabBar()->setTabButton(0, side, nullptr);

    connect(tabs_, &QTabWidget::currentChanged, this,
            [this] { setUnread(tabs_->currentWidget(), false); });
    connect(tabs_, &QTabWidget::tabCloseRequested, this, [this](int index) {
        auto* widget = tabs_->widget(index);
        if (widget == pages_.front().widget)
            return;
        tabs_->removeTab(index);
        std::erase_if(pages_, [widget](const Page& page) { return page.widget == widget; });
        widget->deleteLater();
    });
    connect(&connection_, &Connection::messageReceived, this, &Chat::show);
    connect(&connection_, &Connection::messageRefused, this, &Chat::takeBack);
    connect(&connection_, &Connection::fileOffered, this, &Chat::showOffer);
    connect(&connection_, &Connection::transfersChanged, this, &Chat::updateTransfers);
    connect(&connection_, &Connection::stateChanged, this, &Chat::updatePages);
    connect(&connection_, &Connection::serverChanged, this, &Chat::updatePages);
    updatePages();
    updateTransfers();
}

void Chat::changeEvent(QEvent* event) {
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::FontChange)
        for (const auto& page : pages_)
            dress(page);
    QWidget::changeEvent(event);
}

void Chat::dress(const Page& page) {
    const bool native = nativeLook();
    tabs_->tabBar()->setDrawBase(native);
    page.submit->setVisible(!native);
    const auto quiet = palette().color(QPalette::PlaceholderText);
    page.file->setIcon(native ? QIcon{} : icon(QStringLiteral("file"), quiet));  // Without, there is the text.
    page.folder->setIcon(native ? QIcon{} : icon(QStringLiteral("folder"), quiet));
    page.widget->layout()->setContentsMargins(0, native ? 4 : 0, 0, 0);
    page.widget->layout()->setSpacing(native ? 4 : 0);
    auto* compose = page.input->parentWidget()->layout();
    compose->setContentsMargins(native ? QMargins{} : QMargins{8, 4, 4, 4});
    compose->setSpacing(native ? -1 : 2);
    // Colors and shapes are part of what is written.
    page.view->clear();
    page.view->document()->setDocumentMargin(native ? 4 : 16);
    for (const auto& line : page.lines)
        write(page, line);
}

QString Chat::whyFailed(const QString& error) {
    // The other side says it in English, as does the part that sends and receives.
    static const std::pair<QLatin1StringView, const char*> known[]{
        {QLatin1StringView{"the file is not offered any more"}, QT_TR_NOOP("This file is not offered any more.")},
        {QLatin1StringView{"the other side cancelled"}, QT_TR_NOOP("The other side cancelled.")},
        {QLatin1StringView{"no connection to the other side"}, QT_TR_NOOP("No connection to the other side.")},
        {QLatin1StringView{"the other side has left"}, QT_TR_NOOP("The other side has left.")},
        {QLatin1StringView{"the connection to the server ended"}, QT_TR_NOOP("The connection to the server ended.")},
        {QLatin1StringView{"the connection ended"}, QT_TR_NOOP("The connection ended.")},
        {QLatin1StringView{"the file has changed since it was offered"},
         QT_TR_NOOP("The file has changed since it was offered.")},
        {QLatin1StringView{"the file cannot be read any more"}, QT_TR_NOOP("The file cannot be read any more.")},
        {QLatin1StringView{"the file cannot be written"}, QT_TR_NOOP("The file cannot be written. Is the disk full?")},
    };
    for (const auto& [english, text] : known)
        if (error == english)
            return tr(text);
    return error;
}

void Chat::addEvent(const QString& text) {
    add(pages_.front(), Line::Kind::Event, escaped(text));
}

void Chat::openConversation(const User& user) {
    auto& page = pageFor(user);
    tabs_->setCurrentWidget(page.widget);
    page.input->setFocus();
}

void Chat::clear() {
    while (pages_.size() > 1) {
        tabs_->removeTab(tabs_->indexOf(pages_.back().widget));
        pages_.back().widget->deleteLater();
        pages_.pop_back();
    }
    pages_.front().view->clear();
    pages_.front().lines.clear();
    pages_.front().input->clear();
    pasted_.reset();  // Nothing is offered any more.
    setUnread(pages_.front().widget, false);
}

Chat::Page Chat::createPage(const QString& name) {
    Page page;
    page.name = name;
    page.widget = new QWidget;
    page.view = new QTextBrowser;
    page.view->setAccessibleName(tr("Messages"));
    page.view->document()->setMaximumBlockCount(kMaxLines);
    page.view->setOpenLinks(false);
    connect(page.view, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
        if (url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http"))
            QDesktopServices::openUrl(url);
        else if (url.scheme() == kOfferScheme)
            save(url.path().toUInt());
    });
    page.input = new MessageInput;
    page.input->setToolTip(tr("Shift+Enter begins a new line. Files and pictures can be pasted."));
    page.input->setAccessibleName(tr("Message"));
    connect(page.input, &MessageInput::submitted, this, [this, widget = page.widget] { send(widget); });
    // Later, as the input is still busy with the clipboard.
    connect(page.input, &MessageInput::filesPasted, this, qOverload<const QStringList&>(&Chat::paste),
            Qt::QueuedConnection);
    connect(page.input, &MessageInput::imagePasted, this, qOverload<const QImage&>(&Chat::paste),
            Qt::QueuedConnection);
    page.file = new QToolButton;
    page.file->setText(tr("File…"));
    page.file->setToolTip(tr("Send a file. You can also drop files and folders here."));
    connect(page.file, &QToolButton::clicked, this, &Chat::chooseFiles);
    page.folder = new QToolButton;
    page.folder->setText(tr("Folder…"));
    page.folder->setToolTip(tr("Send a folder with everything in it."));
    connect(page.folder, &QToolButton::clicked, this, &Chat::chooseFolder);

    auto* layout = new QVBoxLayout{page.widget};
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(page.view, 1);
    page.submit = new QPushButton{tr("Send")};
    page.submit->setObjectName("submit");
    connect(page.submit, &QPushButton::clicked, this, [this, widget = page.widget] { send(widget); });
    auto* compose = new QFrame;
    compose->setObjectName("compose");
    auto* inputRow = new QHBoxLayout{compose};
    inputRow->addWidget(page.input, 1);
    // They stay at the bottom while the text grows.
    for (auto* button : std::initializer_list<QWidget*>{page.file, page.folder, page.submit})
        inputRow->addWidget(button, 0, Qt::AlignBottom);
    layout->addWidget(compose);
    tabs_->addTab(page.widget, tabTitle(name));
    dress(page);
    return page;
}

Chat::Page& Chat::pageFor(const User& user) {
    const auto found = std::find_if(pages_.begin() + 1, pages_.end(), [&](const Page& page) {
        return page.sessionId == user.sessionId;
    });
    if (found != pages_.end())
        return *found;
    auto page = createPage(QString::fromStdString(user.nickname));
    page.sessionId = user.sessionId;
    page.accountId = user.accountId;
    pages_.push_back(std::move(page));
    updatePages();
    return pages_.back();
}

void Chat::showAttention() {
    if (attention_ && tabs_->indexOf(attention_) >= 0)
        tabs_->setCurrentWidget(attention_);
}

void Chat::wantAttention(const Page& page, const QString& title, const QString& text) {
    attention_ = page.widget;
    QApplication::alert(window());  // Does nothing if we are in front.
    Q_EMIT attentionWanted(title, text);
}

void Chat::show(const TextMessage& message) {
    const auto& users = connection_.server().users;
    const auto text = QString::fromStdString(message.text);
    const auto* self = connection_.self();
    const bool mention = !message.to && self && message.from != self->sessionId &&
                         mentions(text, QString::fromStdString(self->nickname));
    if (message.from == 0 && message.announcement) {
        add(pages_.front(), Line::Kind::Says, messageHtml(text), tr("Announcement").toHtmlEscaped(), false, true);
        if (pages_.front().widget != tabs_->currentWidget())
            setUnread(pages_.front().widget, true);
        wantAttention(pages_.front(), tr("Announcement to everybody"), text);
        return;
    }
    if (message.from == 0 && !message.botName.empty()) {
        // A bot that is not connected, through the HTTP API. There is nobody to answer.
        const auto name = tr("%1 (bot)").arg(QString::fromStdString(message.botName));
        add(pages_.front(), Line::Kind::Says, messageHtml(text),
            (message.to ? tr("%1 to you").arg(name) : name).toHtmlEscaped(), false, mention);
        if (pages_.front().widget != tabs_->currentWidget())
            setUnread(pages_.front().widget, true);
        if (message.to || mention)
            wantAttention(pages_.front(), message.to ? tr("%1 to you").arg(name) : tr("%1 mentions you").arg(name), text);
        return;
    }
    const auto author = users.find(message.from);
    if (author == users.end())
        return;
    const bool own = message.from == connection_.server().ownSessionId;
    auto* page = &pages_.front();
    if (message.to) {
        const auto other = own ? users.find(*message.to) : author;
        if (other == users.end())
            return;
        page = &pageFor(other->second);
    }
    const auto nickname = QString::fromStdString(author->second.nickname);
    const auto name = author->second.bot ? tr("%1 (bot)").arg(nickname) : nickname;
    add(*page, Line::Kind::Says, messageHtml(text), name.toHtmlEscaped(), own, mention);
    if (own)
        return;
    if (page->widget != tabs_->currentWidget())
        setUnread(page->widget, true);
    if (message.to || mention)
        wantAttention(*page, message.to ? tr("%1 to you").arg(name) : tr("%1 mentions you").arg(name), text);
}

void Chat::add(Page& page, Line::Kind kind, const QString& html, const QString& name, bool own,
               bool mention) {
    if (page.lines.size() >= kMaxLines)
        page.lines.erase(page.lines.begin());
    page.lines.push_back({kind, QTime::currentTime().toString(QStringLiteral("HH:mm")), name, html, own, mention});
    write(page, page.lines.back());
}

void Chat::write(const Page& page, const Line& line) {
    const bool event = line.kind == Line::Kind::Event;
    auto html = line.html;
    if (line.mention) {
        // A little of the accent color behind it, so that the text stays readable.
        const auto base = palette().color(QPalette::Base), accent = palette().color(QPalette::Accent);
        const auto mix = [](int a, int b) { return (a * 7 + b * 3) / 10; };
        const QColor behind{mix(base.red(), accent.red()), mix(base.green(), accent.green()),
                            mix(base.blue(), accent.blue())};
        html = QStringLiteral("<span style=\"background-color: %1\">%2</span>").arg(behind.name(), html);
    }
    if (nativeLook()) {
        const auto text = event ? QStringLiteral("<i>%1</i>").arg(html)
                                : QStringLiteral("<b>%1%2</b> %3")
                                      .arg(line.name, line.kind == Line::Kind::Says ? QStringLiteral(":") : QString{},
                                           html);
        // Only scrolls if the newest line was visible before.
        page.view->append(QStringLiteral("<span style=\"white-space: pre-wrap\">%1&nbsp; %2</span>").arg(line.time, text));
        return;
    }
    const auto* bar = page.view->verticalScrollBar();
    const bool atEnd = bar->value() >= bar->maximum();
    const auto quiet = QStringLiteral("color: %1; font-size: %2pt")
                           .arg(palette().color(QPalette::PlaceholderText).name())
                           .arg(QApplication::font().pointSizeF() * 0.9);
    const auto author = (line.own ? ownColor() : palette().color(QPalette::Text)).name();
    page.view->append(event ? QStringLiteral("<span style=\"%1\">%2&ensp;%3</span>")
                                  .arg(quiet, line.time, html)
                            : QStringLiteral("<span style=\"font-weight: 600; color: %1\">%2</span>&ensp;"
                                             "<span style=\"%3\">%4</span><br>"
                                             "<span style=\"white-space: pre-wrap\">%5</span>")
                                  .arg(author, line.name, quiet, line.time, html));
    QTextCursor last{page.view->document()->lastBlock()};
    QTextBlockFormat room;
    room.setTopMargin(last.block().blockNumber() > 0 ? 12 : 0);
    last.mergeBlockFormat(room);
    if (atEnd)
        page.view->verticalScrollBar()->setValue(page.view->verticalScrollBar()->maximum());
}

void Chat::setUnread(const QWidget* widget, bool unread) {
    for (const auto& page : pages_)
        if (page.widget == widget)
            tabs_->setTabText(tabs_->indexOf(page.widget),
                              (unread ? QStringLiteral("● ") : QString{}) + tabTitle(page.name));
}

/// Follows who is there and what we may do.
void Chat::updatePages() {
    const auto& server = connection_.server();
    const bool online = connection_.state() == Connection::State::Online;
    const auto* self = connection_.self();

    const auto channel = self ? server.channels.find(self->channelId) : server.channels.end();
    const bool present = online && channel != server.channels.end();
    const auto update = [](const Page& page, bool enabled, const QString& hint) {
        page.input->setEnabled(enabled);
        page.submit->setEnabled(enabled);
        page.input->setHint(hint);
    };
    const bool files = online && connection_.filesSupported();
    for (auto* button : {pages_.front().file, pages_.front().folder}) {
        button->setVisible(files);
        button->setEnabled(present && connection_.maySendFiles(self->channelId));
    }
    const bool mayWrite = present && connection_.can(permission::kWrite, self->channelId);
    update(pages_.front(), mayWrite,
           mayWrite  ? tr("Message to everyone in %1").arg(QString::fromStdString(channel->second.name))
           : present ? tr("You cannot write in this channel")
                     : QString{});

    for (auto& page : pages_) {
        if (&page == &pages_.front())
            continue;
        // After an interruption, numbers of sessions may belong to somebody else. Only an
        // account proves that it is the same person.
        if (!online || !server.users.contains(page.sessionId))
            page.sessionId = 0;
        if (online && !page.sessionId && page.accountId)
            for (const auto& [id, user] : server.users)
                if (user.accountId == page.accountId) {
                    page.sessionId = id;
                    page.name = QString::fromStdString(user.nickname);  // Which may be another one now.
                    const int tab = tabs_->indexOf(page.widget);
                    const bool unread = tabs_->tabText(tab).startsWith(u'●');
                    setUnread(page.widget, unread);
                }
        for (auto* button : {page.file, page.folder}) {
            button->setVisible(files);
            button->setEnabled(page.sessionId && connection_.maySendFiles(std::nullopt));
        }
        const bool may = connection_.can(permission::kWrite);
        update(page, page.sessionId && may,
               !page.sessionId ? tr("%1 is not connected").arg(page.name)
               : !may          ? tr("You are not allowed to write messages")
                               : tr("Message to %1").arg(page.name));
    }
}

void Chat::send(QWidget* widget) {
    const auto page = std::find_if(pages_.begin(), pages_.end(),
                                   [widget](const Page& p) { return p.widget == widget; });
    const auto text = page->input->text().trimmed();
    if (text.isEmpty())
        return;
    if (const auto length = text.toUcs4().size(); length > kMaxLength) {
        add(*page, Line::Kind::Event,
            escaped(tr("The message is too long: %1 of at most %2 characters.").arg(length).arg(kMaxLength)));
        return;
    }
    if (page == pages_.begin())
        connection_.writeToChannel(text);
    else
        connection_.writeTo(page->sessionId, text);
    page->input->clear();
    sent_ = {page->widget, text};
}

void Chat::takeBack(const QString& reason) {
    const auto [widget, text] = std::exchange(sent_, {});
    const auto page = std::ranges::find_if(pages_, [&](const Page& p) { return p.widget == widget; });
    if (page == pages_.end())
        return addEvent(reason);
    add(*page, Line::Kind::Event, escaped(reason));
    // Unless the next one is being written already.
    if (page->input->text().isEmpty())
        page->input->setText(text);
}

Chat::Page* Chat::currentPage() {
    const auto page = std::find_if(pages_.begin(), pages_.end(),
                                   [this](const Page& p) { return p.widget == tabs_->currentWidget(); });
    return page == pages_.end() ? nullptr : &*page;
}

bool Chat::mayDropFiles() const {
    const auto* self = connection_.self();
    const auto* current = tabs_->currentWidget();
    if (!self || connection_.state() != Connection::State::Online)
        return false;
    if (current == pages_.front().widget)
        return connection_.maySendFiles(self->channelId);
    const auto page = std::find_if(pages_.begin(), pages_.end(), [current](const Page& p) { return p.widget == current; });
    return page != pages_.end() && page->sessionId && connection_.maySendFiles(std::nullopt);
}

void Chat::sendFiles(const QStringList& paths) {
    auto* page = currentPage();
    if (!page || !mayDropFiles())
        return;
    const auto to = page == &pages_.front() ? std::nullopt : std::optional{page->sessionId};
    for (const auto& path : paths)
        connection_.offerFile(path, to, [this, path, widget = QPointer{page->widget}](Connection::NotOffered why) {
            // The tab may be gone by now, or be another one in the list.
            const auto page = std::ranges::find_if(pages_, [&](const Page& p) { return p.widget == widget; });
            if (!widget || page == pages_.end())
                return;
            const auto text = why == Connection::NotOffered::Moved
                                  ? tr("%1 was not sent, as you are not where you were any more")
                                  : tr("%1 cannot be sent: it is empty or cannot be read");
            add(*page, Line::Kind::Event, escaped(text.arg(QFileInfo{path}.fileName())));
        });
}

bool Chat::askToSend(const QString& what, const QPixmap& preview) {
    const auto* page = currentPage();
    if (!page)
        return false;
    if (!mayDropFiles()) {
        add(*currentPage(), Line::Kind::Event, escaped(tr("You cannot send files here.")));
        return false;
    }
    const bool toChannel = page == &pages_.front();
    const auto target = [&, widget = page->widget]() -> std::uint32_t {
        // It may be another one, or none, when the question is answered.
        const auto* now = currentPage();
        const auto* self = connection_.self();
        return !now || now->widget != widget || !self ? 0 : toChannel ? self->channelId : now->sessionId;
    };
    const auto before = target();
    const auto name = toChannel ? tr("everyone in %1").arg(
                                      QString::fromStdString(connection_.server().channels.at(before).name))
                                : page->name;
    QMessageBox box{QMessageBox::Question, tr("Send"), tr("Send %1 to %2?").arg(what, name), QMessageBox::NoButton, this};
    box.setObjectName("pasteBox");
    box.setTextFormat(Qt::PlainText);
    if (!preview.isNull())
        box.setIconPixmap(preview);
    auto* yes = box.addButton(tr("Send"), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(yes);
    box.exec();
    if (box.clickedButton() != yes)
        return false;
    if (before == 0 || target() != before || !mayDropFiles()) {
        addEvent(tr("Nothing was sent, as you are somewhere else now."));
        return false;
    }
    return true;
}

void Chat::paste(const QStringList& paths) {
    const auto what = paths.size() == 1 ? QFileInfo{paths.front()}.fileName() : tr("%1 files").arg(paths.size());
    if (askToSend(what))
        sendFiles(paths);
}

void Chat::paste(const QImage& image) {
    const QSize most{360, 240};
    const auto preview = image.width() > most.width() || image.height() > most.height()
                             ? image.scaled(most, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                             : image;
    if (!askToSend(tr("this picture (%1 × %2)").arg(image.width()).arg(image.height()), QPixmap::fromImage(preview)))
        return;
    if (!pasted_)
        pasted_ = std::make_unique<QTemporaryDir>(QDir::temp().filePath(QStringLiteral("openspeak-pasted-XXXXXX")));
    const auto name = tr("Picture") + QDateTime::currentDateTime().toString(QStringLiteral(" yyyy-MM-dd HH-mm-ss"));
    auto path = pasted_->filePath(name + QStringLiteral(".png"));
    for (int n = 2; QFileInfo::exists(path); ++n)
        path = pasted_->filePath(QStringLiteral("%1 (%2).png").arg(name).arg(n));
    if (!pasted_->isValid() || !image.save(path)) {
        addEvent(tr("The picture could not be saved in order to send it."));
        return;
    }
    sendFiles({path});
}

void Chat::chooseFiles() {
    const auto paths = QFileDialog::getOpenFileNames(this, tr("Send files"));
    if (!paths.isEmpty())
        sendFiles(paths);
}

void Chat::chooseFolder() {
    const auto path = QFileDialog::getExistingDirectory(this, tr("Send a folder"));
    if (!path.isEmpty())
        sendFiles({path});
}

void Chat::dragEnterEvent(QDragEnterEvent* event) {
    const auto urls = event->mimeData()->urls();
    if (!urls.isEmpty() && std::all_of(urls.begin(), urls.end(), [](const QUrl& u) { return u.isLocalFile(); }) &&
        mayDropFiles())
        event->acceptProposedAction();
}

void Chat::dropEvent(QDropEvent* event) {
    QStringList paths;
    for (const auto& url : event->mimeData()->urls())
        if (url.isLocalFile())
            paths << url.toLocalFile();
    sendFiles(paths);
    event->acceptProposedAction();
}

void Chat::showOffer(const FileOffer& offer) {
    const auto& users = connection_.server().users;
    const auto author = users.find(offer.from);
    if (author == users.end())
        return;
    const bool own = offer.from == connection_.server().ownSessionId;
    auto* page = &pages_.front();
    if (offer.to) {
        const auto other = own ? users.find(*offer.to) : author;
        if (other == users.end())
            return;
        page = &pageFor(other->second);
    }
    const auto file = QStringLiteral("%1 (%2)").arg(QString::fromStdString(offer.name), sizeText(offer.size));
    if (own) {
        const auto text = offer.folder ? tr("You offer the folder %1") : tr("You offer %1");
        add(*page, Line::Kind::Event, escaped(text.arg(file)));
        return;
    }
    const auto text = offer.folder ? tr("offers the folder %1") : tr("offers %1");
    add(*page, Line::Kind::Does,
        QStringLiteral("%1 <a href=\"%2:%3\">%4</a>")
            .arg(escaped(text.arg(file)), kOfferScheme, QString::number(offer.offerId), tr("Save…")),
        QString::fromStdString(author->second.nickname).toHtmlEscaped());
    if (page->widget != tabs_->currentWidget())
        setUnread(page->widget, true);
    if (offer.to)
        wantAttention(*page, tr("%1 to you").arg(QString::fromStdString(author->second.nickname)), text.arg(file));
}

void Chat::save(std::uint32_t offerId) {
    const auto* offer = connection_.offer(offerId);
    if (!offer) {
        // Where the link is that was clicked.
        add(*currentPage(), Line::Kind::Event, escaped(tr("This file is not offered any more.")));
        return;
    }
    const QDir downloads{QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)};
    const auto name = safeFileName(QString::fromStdString(offer->name));
    if (offer->folder) {
        // Into the folder chosen, under its own name, which nothing there has yet.
        const auto where = QFileDialog::getExistingDirectory(this, tr("Save the folder %1 in").arg(name),
                                                             downloads.absolutePath());
        if (where.isEmpty())
            return;
        const QDir parent{where};
        auto path = parent.filePath(name);
        for (int n = 2; QFileInfo::exists(path) || QFileInfo::exists(path + QStringLiteral(".part")); ++n)
            path = parent.filePath(QStringLiteral("%1 (%2)").arg(name).arg(n));
        connection_.acceptFile(offerId, path);
        return;
    }
    const auto path = QFileDialog::getSaveFileName(this, tr("Save file"), downloads.filePath(name));
    if (!path.isEmpty())
        connection_.acceptFile(offerId, path);
}

void Chat::updateTransfers() {
    const auto& transfers = connection_.transfers();
    // Rows of transfers that are gone, which are always those that are over.
    for (auto it = rows_.begin(); it != rows_.end();) {
        if (std::none_of(transfers.begin(), transfers.end(), [&](const Transfer& t) { return t.id == it->id; })) {
            it->widget->deleteLater();
            it = rows_.erase(it);
        } else {
            ++it;
        }
    }
    bool finished = false;
    for (const auto& transfer : transfers) {
        auto row = std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return r.id == transfer.id; });
        if (row == rows_.end()) {
            Row created{transfer.id, new QWidget, new QLabel, new QProgressBar, new QPushButton};
            // Names of files and people come from others: never read as HTML, which could load
            // pictures from anywhere, on Windows from shares that ask for the password hash.
            created.label->setTextFormat(Qt::PlainText);
            auto* layout = new QHBoxLayout{created.widget};
            layout->setContentsMargins({});
            layout->addWidget(created.label, 1);
            created.progress->setMaximumWidth(120);
            created.progress->setTextVisible(false);
            layout->addWidget(created.progress);
            layout->addWidget(created.button);
            rowsLayout_->addWidget(created.widget);
            connect(created.button, &QPushButton::clicked, this, [this, id = transfer.id] {
                for (const auto& t : connection_.transfers()) {
                    if (t.id != id)
                        continue;
                    if (t.status == Transfer::Status::Done)
                        QDesktopServices::openUrl(
                            QUrl::fromLocalFile(t.folder ? t.path : QFileInfo{t.path}.absolutePath()));
                    else
                        connection_.cancelTransfer(id);
                }
            });
            rows_.push_back(created);
            row = std::prev(rows_.end());
        }
        const auto name = transfer.sending ? tr("%1 to %2", "a file, a person") : tr("%1 from %2", "a file, a person");
        QString status;
        switch (transfer.status) {
        case Transfer::Status::Waiting:
            status = tr("waiting until others are done");
            break;
        case Transfer::Status::Connecting:
            status = tr("connecting…");
            break;
        case Transfer::Status::Running:
            status = transfer.relayed ? tr("through the server, encrypted") : tr("directly");
            if (transfer.bytesPerSecond > 0)
                status += QStringLiteral(" · %1/s").arg(sizeText(static_cast<std::uint64_t>(transfer.bytesPerSecond)));
            if (const auto left = transfer.secondsLeft())
                status += QStringLiteral(" · ") + tr("%1 left").arg(durationText(*left));
            break;
        case Transfer::Status::Done:
            status = transfer.sending ? tr("sent") : tr("saved");
            break;
        case Transfer::Status::Failed:
            status = tr("failed");
            break;
        case Transfer::Status::Cancelled:
            status = tr("cancelled");
            break;
        }
        const bool running = transfer.status == Transfer::Status::Waiting ||
                             transfer.status == Transfer::Status::Connecting || transfer.status == Transfer::Status::Running;
        finished = finished || !running;
        row->label->setText(name.arg(transfer.name, transfer.peerName) + QStringLiteral(" – ") + status);
        row->label->setToolTip(Qt::convertFromPlainText(transfer.error.isEmpty() ? transfer.path : whyFailed(transfer.error)));
        row->progress->setRange(0, 1000);
        row->progress->setValue(transfer.size ? static_cast<int>(transfer.bytes * 1000 / transfer.size) : 0);
        row->progress->setVisible(running);
        row->button->setText(running ? tr("Cancel") : tr("Show"));
        row->button->setVisible(running || (transfer.status == Transfer::Status::Done && !transfer.sending));
    }
    transfers_->setVisible(!transfers.empty());
    clearTransfers_->setVisible(finished);
}

}  // namespace openspeak::app

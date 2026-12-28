#include "app/connect_page.hpp"

#include <QCheckBox>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

#include "app/icons.hpp"
#include "app/secrets.hpp"
#include "app/server_finder.hpp"

namespace openspeak::app {

ConnectPage::ConnectPage(const Settings& settings, QWidget* parent)
    : QWidget{parent}, encrypted_{settings.server.encrypted} {
    auto* title = new QLabel{tr("Connect to a server")};
    title->setObjectName("connectTitle");
    auto font = title->font();
    font.setPointSizeF(font.pointSizeF() * 1.6);
    title->setFont(font);

    host_ = new QLineEdit{settings.server.host};
    host_->setPlaceholderText(tr("voice.example.org"));
    host_->setObjectName("host");
    nickname_ = new QLineEdit{settings.nickname};
    nickname_->setMaxLength(32);
    nickname_->setObjectName("nickname");
    password_ = new QLineEdit;
    password_->setEchoMode(QLineEdit::Password);
    password_->setObjectName("password");

    remember_ = new QCheckBox{tr("&Remember password")};
    remember_->setObjectName("rememberPassword");
    remember_->setToolTip(tr("Kept on this computer once you are connected, encrypted for your user account."));

    form_ = new QWidget;
    auto* form = new QFormLayout{form_};
    form->setContentsMargins({});
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapAllRows);
    form->addRow(tr("&Address"), host_);
    form->addRow(tr("&Nickname"), nickname_);
    form->addRow(tr("&Password"), password_);
    if (canProtect()) {
        form->addRow(QString{}, remember_);
    } else {
        remember_->setParent(this);
        remember_->hide();
    }

    error_ = new QLabel;
    error_->setObjectName("error");
    error_->setTextFormat(Qt::PlainText);
    error_->setWordWrap(true);
    error_->hide();

    button_ = new QPushButton;
    button_->setObjectName("connect");
    button_->setAutoDefault(true);
    button_->setDefault(true);

    // Devices and the log folder, also before the first connection.
    auto* openSettings = new QPushButton{tr("Settings")};
    openSettings->setObjectName("settings");
    openSettings->setAutoDefault(false);
    connect(openSettings, &QPushButton::clicked, this, &ConnectPage::settingsRequested);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(openSettings);
    buttons->addStretch();
    buttons->addWidget(button_);

    // Servers used before, to choose instead of typing.
    list_ = new QListWidget;
    list_->setObjectName("servers");
    list_->setAccessibleName(tr("Servers"));
    list_->setIconSize({16, 16});
    list_->setMaximumHeight(list_->sizeHintForRow(0) > 0 ? list_->sizeHintForRow(0) * 6 : 130);
    favorite_ = new QPushButton;
    favorite_->setObjectName("favorite");
    favorite_->setAutoDefault(false);
    remove_ = new QPushButton{tr("Remove")};
    remove_->setObjectName("removeServer");
    remove_->setAutoDefault(false);
    auto* serverButtons = new QHBoxLayout;
    serverButtons->addWidget(favorite_);
    serverButtons->addWidget(remove_);
    serverButtons->addStretch();
    serverBox_ = new QWidget;
    auto* serverLayout = new QVBoxLayout{serverBox_};
    serverLayout->setContentsMargins({});
    serverLayout->addWidget(new QLabel{tr("Servers")});
    serverLayout->addWidget(list_);
    serverLayout->addLayout(serverButtons);

    // Servers nearby, so that nobody has to ask for the address at a LAN party.
    foundList_ = new QListWidget;
    foundList_->setObjectName("foundServers");
    foundList_->setAccessibleName(tr("Servers in the local network"));
    foundList_->setIconSize({16, 16});
    foundList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    foundBox_ = new QWidget;
    foundBox_->setObjectName("foundBox");
    auto* foundLayout = new QVBoxLayout{foundBox_};
    foundLayout->setContentsMargins({});
    foundLayout->addWidget(new QLabel{tr("Found in the local network")});
    foundLayout->addWidget(foundList_);
    foundBox_->hide();

    auto* column = new QWidget;
    column->setMaximumWidth(460);
    auto* layout = new QVBoxLayout{column};
    layout->setSpacing(14);
    layout->addStretch(1);
    layout->addWidget(title);
    layout->addWidget(serverBox_);
    layout->addWidget(foundBox_);
    layout->addWidget(form_);
    layout->addWidget(error_);
    layout->addLayout(buttons);
    layout->addStretch(2);

    auto* content = new QWidget;
    auto* sides = new QHBoxLayout{content};
    sides->setContentsMargins(24, 24, 24, 24);
    sides->addStretch(1);
    sides->addWidget(column, 100);
    sides->addStretch(1);

    // With servers of both kinds, a small window has no room for everything.
    scroll_ = new QScrollArea;
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setFocusPolicy(Qt::NoFocus);
    scroll_->setWidgetResizable(true);
    scroll_->setWidget(content);
    content->setAutoFillBackground(false);
    scroll_->viewport()->setAutoFillBackground(false);
    auto* outer = new QVBoxLayout{this};
    outer->setContentsMargins({});
    outer->addWidget(scroll_);

    connect(button_, &QPushButton::clicked, this, &ConnectPage::submit);
    for (auto* edit : {host_, nickname_, password_})
        connect(edit, &QLineEdit::returnPressed, this, &ConnectPage::submit);
    // A typed address is always encrypted, and its certificate has to be trusted first.
    connect(host_, &QLineEdit::textEdited, this, [this] {
        encrypted_ = true;
        fingerprint_.clear();
        forgetPasswordOfOthers();
        fillIn();
    });
    connect(remember_, &QCheckBox::clicked, this, [this](bool checked) {
        bool changed = false;
        for (auto& saved : servers_)
            if (!checked && !saved.password.isEmpty() && saved.address.sameServer(server())) {
                saved.password.clear();
                changed = true;
            }
        if (changed)
            Q_EMIT serversChanged(servers_);
    });
    // A password belongs to the server it was entered for, and never goes to another.
    connect(password_, &QLineEdit::textChanged, this, [this] { passwordFor_ = server(); });
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        choose(row);
        updateServerButtons();
    });
    connect(list_, &QListWidget::itemActivated, this, [this] {
        if (!connecting_)
            submit();
    });
    connect(foundList_, &QListWidget::currentRowChanged, this, &ConnectPage::chooseFound);
    // Also the one chosen already, after something else was typed.
    connect(foundList_, &QListWidget::itemClicked, this, [this] { chooseFound(foundList_->currentRow()); });
    connect(foundList_, &QListWidget::itemActivated, this, [this] {
        if (!connecting_)
            submit();
    });
    connect(favorite_, &QPushButton::clicked, this, &ConnectPage::toggleFavorite);
    connect(remove_, &QPushButton::clicked, this, &ConnectPage::removeServer);
    setServers(settings.servers);
    setConnecting(false);
    updateHints();
    fillIn();
    (host_->text().isEmpty() ? host_ : nickname_->text().isEmpty() ? nickname_ : password_)->setFocus();
}

void ConnectPage::changeEvent(QEvent* event) {
    if (event->type() == QEvent::PaletteChange) {
        updateIcons();
        if (!error_->isHidden())
            showError(error_->text());
    }
    QWidget::changeEvent(event);
}

void ConnectPage::showEvent(QShowEvent* event) {
    if (finder_)
        finder_->start();
    QWidget::showEvent(event);
}

void ConnectPage::hideEvent(QHideEvent* event) {
    if (finder_)
        finder_->stop();
    QWidget::hideEvent(event);
}

void ConnectPage::setFinder(ServerFinder* finder) {
    finder_ = finder;
    connect(finder_, &ServerFinder::changed, this, &ConnectPage::showFound);
    if (isVisible())
        finder_->start();
}

ServerAddress ConnectPage::server() const {
    return {host_->text().trimmed(), encrypted_, fingerprint_};
}
QString ConnectPage::nickname() const { return nickname_->text().trimmed(); }
QString ConnectPage::password() const { return password_->text(); }
bool ConnectPage::rememberPassword() const { return canProtect() && remember_->isChecked(); }

void ConnectPage::setServers(const QList<SavedServer>& servers) {
    servers_ = servers;
    const QSignalBlocker quiet{list_};
    list_->clear();
    int current = -1;
    for (const auto& server : servers_) {
        auto* item = new QListWidgetItem{server.title(), list_};
        item->setToolTip(server.address.host);
        if (current < 0 && server.address.host.compare(host_->text().trimmed(), Qt::CaseInsensitive) == 0)
            current = list_->count() - 1;
    }
    list_->setCurrentRow(current);
    serverBox_->setVisible(!servers_.isEmpty());
    updateIcons();
    updateServerButtons();
}

void ConnectPage::updateIcons() {
    const auto star = icon(QStringLiteral("star"), palette().color(QPalette::Text));
    const auto plain = icon(QStringLiteral("server"), palette().color(QPalette::PlaceholderText));
    for (int i = 0; i < list_->count(); ++i)
        list_->item(i)->setIcon(servers_[i].favorite ? star : plain);
    for (int i = 0; i < foundList_->count(); ++i)
        foundList_->item(i)->setIcon(plain);
    favorite_->setIcon(icon(QStringLiteral("star"), palette().color(QPalette::ButtonText)));
}

void ConnectPage::setServer(const ServerAddress& address) {
    host_->setText(address.host);
    encrypted_ = address.encrypted;
    fingerprint_ = address.fingerprint;
    forgetPasswordOfOthers();
    fillIn();
}

void ConnectPage::fillIn() {
    const auto known = std::ranges::find_if(
        servers_, [this](const SavedServer& s) { return s.address.sameServer(server()); });
    if (known == servers_.end())
        return;
    if (!known->nickname.isEmpty())
        nickname_->setText(known->nickname);
    // What was typed for this server counts more than what is kept.
    if (!password_->text().isEmpty() || known->password.isEmpty())
        return;
    if (const auto password = QString::fromUtf8(unprotect(known->password)); !password.isEmpty()) {
        password_->setText(password);
        remember_->setChecked(true);
    }
}

void ConnectPage::forgetPasswordOfOthers() {
    if (!password_->text().isEmpty() && !server().sameServer(passwordFor_)) {
        password_->clear();
        remember_->setChecked(false);
    }
}

void ConnectPage::choose(int row) {
    if (row < 0 || row >= servers_.size())
        return;
    const QSignalBlocker quiet{foundList_};
    foundList_->setCurrentRow(-1);
    setServer(servers_[row].address);
}

void ConnectPage::chooseFound(int row) {
    if (!finder_ || row < 0 || row >= finder_->found().size())
        return;
    {
        const QSignalBlocker quiet{list_};
        list_->setCurrentRow(-1);
    }
    updateServerButtons();
    setServer(finder_->found()[row].address);
}

void ConnectPage::showFound() {
    const auto* item = foundList_->currentItem();
    const auto chosen = item ? item->data(Qt::UserRole).toString() : QString{};
    const QSignalBlocker quiet{foundList_};
    foundList_->clear();
    int current = -1;
    for (const auto& server : finder_->found()) {
        const auto& host = server.address.host;
        const auto name = server.name.isEmpty() ? tr("Server") : server.name;
        //: A server in the local network: name, address, and how many people are connected.
        const auto text = tr("%1 (%2) · %3 online").arg(name, host, QString::number(server.people));
        auto* entry = new QListWidgetItem{text, foundList_};
        // The name comes from anybody in the network, and Qt would take tags in it for formatting.
        entry->setToolTip(QStringLiteral("<p>%1</p>").arg(text.toHtmlEscaped()));
        entry->setData(Qt::UserRole, host);
        if (host == chosen)
            current = foundList_->count() - 1;
    }
    foundList_->setCurrentRow(current);
    updateIcons();
    foundBox_->setVisible(foundList_->count() > 0);
    // As high as it needs to be, up to three servers. The theme decides what is around them.
    if (const int row = foundList_->sizeHintForRow(0); row > 0)
        foundList_->setFixedHeight(row * std::min(foundList_->count(), 3) + foundList_->height() -
                                   foundList_->contentsRect().height());
}

void ConnectPage::toggleFavorite() {
    const int row = list_->currentRow();
    if (row < 0 || row >= servers_.size())
        return;
    auto server = servers_[row];
    if (!server.favorite) {
        bool ok = false;
        const auto name = QInputDialog::getText(this, tr("Add to favorites"), tr("Name in the list:"),
                                                QLineEdit::Normal,
                                                server.label().isEmpty() ? server.address.host : server.label(), &ok);
        if (!ok)
            return;
        // The address or the server's own name is no name of one's own: that one follows renames.
        const auto chosen = name.trimmed();
        server.name = chosen == server.address.host || chosen == server.serverName ? QString{} : chosen;
        server.favorite = true;
    } else {
        server.favorite = false;
        server.name.clear();
    }
    servers_.removeAt(row);
    // Favorites at the end of the favorites, the others at the top of the others.
    const auto firstOther =
        std::ranges::find_if(servers_, [](const SavedServer& s) { return !s.favorite; }) - servers_.begin();
    servers_.insert(firstOther, server);
    const auto host = server.address.host;
    setServers(servers_);
    for (int i = 0; i < servers_.size(); ++i)
        if (servers_[i].address.host == host)
            list_->setCurrentRow(i);
    Q_EMIT serversChanged(servers_);
}

void ConnectPage::removeServer() {
    const int row = list_->currentRow();
    if (row < 0 || row >= servers_.size())
        return;
    servers_.removeAt(row);
    setServers(servers_);
    Q_EMIT serversChanged(servers_);
}

void ConnectPage::updateServerButtons() {
    const int row = list_->currentRow();
    const bool chosen = row >= 0 && row < servers_.size();
    favorite_->setEnabled(chosen);
    remove_->setEnabled(chosen);
    const bool favorite = chosen && servers_[row].favorite;
    favorite_->setText(favorite ? tr("Remove from favorites") : tr("Add to favorites…"));
}

void ConnectPage::setConnecting(bool connecting) {
    connecting_ = connecting;
    form_->setEnabled(!connecting);
    serverBox_->setEnabled(!connecting);
    foundBox_->setEnabled(!connecting);
    button_->setText(connecting ? tr("Cancel") : tr("Connect"));
    if (connecting)
        error_->hide();
}

void ConnectPage::showError(const QString& message) {
    auto palette = error_->palette();
    palette.setColor(QPalette::WindowText, warningColor());
    error_->setPalette(palette);
    error_->setText(message);
    error_->setVisible(!message.isEmpty());
    // Once it has its place.
    if (!message.isEmpty())
        QTimer::singleShot(0, this, [this] { scroll_->ensureWidgetVisible(error_); });
}

void ConnectPage::submit() {
    if (connecting_) {
        Q_EMIT cancelRequested();
    } else if (server().url().isEmpty()) {
        showError(tr("Enter the address of a server, for example voice.example.org or "
                     "192.168.1.10:9870."));
        host_->setFocus();
    } else if (nickname().isEmpty()) {
        showError(tr("Enter the name that others will see."));
        nickname_->setFocus();
    } else {
        Q_EMIT connectRequested();
    }
}

void ConnectPage::updateHints() {
    password_->setPlaceholderText(tr("Only if the server has one"));
}

}  // namespace openspeak::app

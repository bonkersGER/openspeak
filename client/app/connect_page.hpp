#pragma once

#include <QWidget>

#include "app/settings.hpp"

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QScrollArea;

namespace openspeak::app {

class ServerFinder;

/// The form shown while there is no connection.
class ConnectPage : public QWidget {
    Q_OBJECT

public:
    explicit ConnectPage(const Settings& settings, QWidget* parent = nullptr);

    ServerAddress server() const;
    QString nickname() const;
    QString password() const;
    /// Whether the password shall be kept for the next time.
    bool rememberPassword() const;

    /// Puts this address into the fields, as if it had been chosen in the list.
    void setServer(const ServerAddress& address);
    void setConnecting(bool connecting);
    void showError(const QString& message);
    /// Favorites first, then those used last.
    void setServers(const QList<SavedServer>& servers);
    const QList<SavedServer>& servers() const { return servers_; }
    /// Offers what it finds in the local network, and lets it search only while this page shows.
    void setFinder(ServerFinder* finder);

Q_SIGNALS:
    void connectRequested();
    void cancelRequested();
    void settingsRequested();
    /// The user changed the list: a favorite, a name, a password not kept any more, or one less.
    void serversChanged(const QList<openspeak::app::SavedServer>& servers);

protected:
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void submit();
    void updateHints();
    /// Puts the address of the chosen server into the fields.
    void choose(int row);
    void chooseFound(int row);
    void showFound();
    /// Nickname and password as used there the last time, if the server in the fields is known.
    void fillIn();
    /// Empties the password if it was entered for another server than the one now chosen.
    void forgetPasswordOfOthers();
    void toggleFavorite();
    void removeServer();
    void updateServerButtons();
    /// In the colors of the theme.
    void updateIcons();

    QLineEdit* host_;
    QLineEdit* nickname_;
    QLineEdit* password_;
    QCheckBox* remember_;
    /// The server the password was entered for.
    ServerAddress passwordFor_;
    QScrollArea* scroll_;
    QLabel* error_;
    QPushButton* button_;
    QWidget* form_;
    QListWidget* list_;
    QPushButton* favorite_;
    QPushButton* remove_;
    QWidget* serverBox_;
    QList<SavedServer> servers_;
    ServerFinder* finder_ = nullptr;
    QListWidget* foundList_;
    QWidget* foundBox_;
    /// Of the address in the field, as the chosen server or a link has it.
    bool encrypted_ = true;
    QString fingerprint_;
    bool connecting_ = false;
};

}  // namespace openspeak::app

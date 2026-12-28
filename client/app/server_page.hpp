#pragma once

#include <QSet>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

#include <map>

#include "app/connection.hpp"
#include "app/connection_stats.hpp"

class QBoxLayout;
class QLabel;
class QMenu;
class QPushButton;
class QSplitter;
class QTreeWidget;
class QTreeWidgetItem;

namespace openspeak::app {

class Chat;
class ConnectionStatus;

/// Channels, people and what happens on the server we are connected to.
class ServerPage : public QWidget {
    Q_OBJECT

public:
    /// What people dragged in the tree carry: their session ids, separated by spaces.
    static constexpr const char* kSessionMime = "application/x-openspeak-session";

    ServerPage(Connection& connection, Audio& audio, QWidget* parent = nullptr);

    void setTransmitHint(const QString& hint);
    /// Empty if there is none on this system.
    void setWhisperKey(const QString& name);
    /// The same for speaking with priority.
    void setPriorityKey(const QString& name);
    /// Whether the buttons at the bottom carry texts next to their symbols, as far as there is room.
    void setButtonTexts(bool texts);
    void log(const QString& text);
    /// Copies a link that brings others to this server.
    void copyInvitation();
    void clear();
    /// What is being shared, such as "Screen 1 (2560 × 1440)" or a window's title; shown while sharing.
    void setSharedSource(const QString& what, bool window);
    /// Where the time since the user last did something comes from, for the connection status.
    void setIdleSource(std::function<std::chrono::seconds()> idle) { stats_.setIdleSource(std::move(idle)); }
    const ConnectionStats& connectionStats() const { return stats_; }
    /// Opens what attentionWanted() told last.
    void showAttention();
    /// Adds what can be done with a channel, a person or, without item, the server.
    void fillMenu(QMenu& menu, const QTreeWidgetItem* item);

    /// The buttons that have a menu to choose a device.
    enum class Device { Microphone, Speaker, Camera };

Q_SIGNALS:
    void settingsRequested();
    /// See Chat::attentionWanted().
    void attentionWanted(const QString& title, const QString& text);
    /// The person wants to choose a screen to share, or another one while sharing.
    void shareRequested();
    /// The person wants to turn their webcam on or off.
    void cameraRequested();
    /// A right click on one of these buttons, or a click on the arrow next to it: then the menu
    /// belongs `above` that place.
    void deviceMenuRequested(openspeak::app::ServerPage::Device device, const QPoint& where, bool above);
    /// The person wants to see the webcams of the channel.
    void camerasRequested();
    /// The person says they are away, or back.
    void awayRequested(bool away);

protected:
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void rebuildTree();
    /// Arranges everything for the theme and the width of the window.
    void dress();
    /// Gives all buttons at the bottom their texts, or none of them if none are wanted or have room.
    void fitButtons();
    void updateState();
    void updateSpeaking();
    enum class Voice { Silent, Speaking, Whispering, Priority };
    void updateUserItem(QTreeWidgetItem* item, const User& user, Voice voice);
    void updateWhisper();
    /// Shows the button only to those who may, and lets go of it otherwise.
    void updatePriority();
    void updateHint();
    static QString unheardText();
    void updateSharing();
    void updateShareCodec();
    void updateCamera();
    /// Colours the symbol of the connection by how well it works.
    void updateLink();
    QString whisperTargets() const;
    void fillChannelMenu(QMenu& menu, std::uint32_t id);
    void fillUserMenu(QMenu& menu, const User& user);
    /// Offers the channels these people can be moved to.
    void addMoves(QMenu& menu, const std::vector<std::uint32_t>& sessions);
    /// Those of them whom we may move into this channel and who are not there yet.
    std::vector<User> movable(const std::vector<std::uint32_t>& sessions, std::uint32_t channel) const;
    void askForChannel(std::optional<std::uint32_t> parent);
    void askForPassword(std::uint32_t id, Connection::PasswordWanted why);
    /// Whether we may create channels of either kind in `parent` or on the top level.
    bool mayCreatePermanent(std::optional<std::uint32_t> parent) const;
    bool mayCreateTemporary(std::optional<std::uint32_t> parent) const;
    void askToKick(const User& user);
    void askToBan(const User& user);
    void joinSelected(QTreeWidgetItem* item);
    QString channelName(std::uint32_t id) const;
    /// With the channels around it, to tell apart those of the same name.
    QString channelPath(std::uint32_t id) const;

    Connection& connection_;
    Audio& audio_;
    QLabel* title_;
    QLabel* status_;
    QTreeWidget* tree_;
    Chat* chat_;
    QWidget* whisperBar_;
    QLabel* whisperText_;
    QPushButton* whisperButton_;
    QPushButton* whisperClear_;
    QString whisperKey_;
    QLabel* hint_;
    /// Whether we talk although our microphone is off, or did a moment ago.
    bool unheard_ = false;
    QElapsedTimer unheardAt_;
    QString transmitHint_;
    /// Who whispers to us, or did a moment ago.
    QString whisperer_;
    QElapsedTimer whisperedAt_;
    QWidget* shareBar_;
    QLabel* shareText_;
    /// What is being shared, said as in a sentence; empty if not known.
    QString shared_;
    QLabel* shareCodec_;
    QTimer shareTimer_;
    QPushButton* shareChange_;
    QPushButton* shareStop_;
    QBoxLayout* sharing_;  ///< What is shared, and the buttons next to or below it.
    QSplitter* parts_;
    QWidget* side_;        ///< The channels, with the name of the server above them.
    QWidget* footer_;
    QBoxLayout* controls_;
    QBoxLayout* bottom_;   ///< We and our buttons, next to each other in a wide window.
    QLabel* own_;
    QPushButton* microphone_;
    QPushButton* sound_;
    QPushButton* share_;
    QPushButton* camera_;
    /// What the buttons at the bottom say next to their symbols: short, as all of them share one row.
    /// The first is shown, and there is room for the others, which it may say instead.
    std::map<QPushButton*, QStringList> captions_;
    bool buttonTexts_ = true;
    /// Next to microphone, sound and camera; each opens the menu of its button.
    std::map<QPushButton*, QPushButton*> arrows_;
    QPushButton* priority_;
    QString priorityKey_;
    QPushButton* link_;
    QPushButton* settings_;
    QPushButton* disconnect_;
    ConnectionStats stats_;
    ConnectionStatus* linkStatus_;
    QTimer speakingTimer_;
    QTimer treeTimer_;  ///< Runs out as soon as nothing else is to do.
    QHash<std::uint32_t, QTreeWidgetItem*> userItems_;
    QSet<std::uint32_t> collapsed_;  ///< Channels somebody has closed in the tree.
    bool keepPassword_ = false;  ///< As chosen the last time the password of a channel was entered.
};

}  // namespace openspeak::app

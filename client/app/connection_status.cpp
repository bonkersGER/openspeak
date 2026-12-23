#include "app/connection_status.hpp"

#include <QEvent>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QScreen>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/connection.hpp"
#include "app/connection_stats.hpp"
#include "app/icons.hpp"
#include "app/theme.hpp"

namespace openspeak::app {
namespace {

/// Loss up to this fills the height of its graph; more is cut off.
constexpr double kLossTop = 0.2;

/// A ping up to this fills the height, unless one was longer.
constexpr double kPingTop = 50;

QColor colorOf(LinkQuality quality) {
    return quality == LinkQuality::Poor ? warningColor() : quality == LinkQuality::Fair ? cautionColor() : speakingColor();
}

QColor colorOfLoss(double loss) { return colorOf(judge(loss, std::nullopt)); }

}  // namespace

TrafficGraph::TrafficGraph(QWidget* parent) : QWidget{parent} {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void TrafficGraph::setBars(std::vector<Bar> bars, double top) {
    bars_ = std::move(bars);
    top_ = top > 0 ? top : 1;
    update();
}

QSize TrafficGraph::sizeHint() const { return {240, 18}; }

void TrafficGraph::paintEvent(QPaintEvent*) {
    QPainter painter{this};
    // Where the bars stand, also before anything was measured.
    auto line = palette().color(QPalette::PlaceholderText);
    line.setAlphaF(0.35f);
    painter.fillRect(QRectF{0, height() - 1.0, static_cast<double>(width()), 1}, line);
    const double step = width() / static_cast<double>(ConnectionStats::kHistory);
    const double gap = std::min(1.0, step / 3);
    const double floor = 2;  // Also zero shows as a short line, as long as it was measured.
    // The newest on the right, the space of seconds not measured yet empty.
    double x = width() - step * static_cast<double>(bars_.size());
    for (const auto& bar : bars_) {
        if (bar.value) {
            const double share = std::clamp(*bar.value / top_, 0.0, 1.0);
            const double h = floor + share * (height() - floor);
            painter.fillRect(QRectF{x, height() - h, step - gap, h}, bar.color);
        }
        x += step;
    }
}

ConnectionStatus::ConnectionStatus(ConnectionStats& stats, Connection& connection, QWidget* parent)
    : QFrame{parent, Qt::Popup}, stats_{stats}, connection_{connection} {
    setObjectName("connectionStatus");
    setFrameShape(QFrame::StyledPanel);
    auto* layout = new QVBoxLayout{this};
    layout->setSpacing(6);
    title_ = new QLabel{tr("Connection status")};
    title_->setObjectName("statusTitle");
    layout->addWidget(title_);

    lossIn_ = addRow(QStringLiteral("chevron-down"), tr("Packet loss (incoming)"));
    lossOut_ = addRow(QStringLiteral("chevron-up"), tr("Packet loss (outgoing)"));
    ping_ = addRow(QStringLiteral("ping"), tr("Ping"));
    idle_ = addRow(QStringLiteral("away"), tr("Idle time"), false);
    filesIn_ = addRow(QStringLiteral("file"), tr("File transfer (incoming)"));
    filesOut_ = addRow(QStringLiteral("file"), tr("File transfer (outgoing)"));
    screen_ = addRow(QStringLiteral("screen"), tr("Screen (outgoing)"));
    camera_ = addRow(QStringLiteral("camera"), tr("Camera (outgoing)"));
    videoIn_ = addRow(QStringLiteral("window"), tr("Screens and cameras (incoming)"));

    lossIn_.widget->setToolTip(tr("Voice of others that did not reach you, over the last seconds in which "
                                  "somebody spoke"));
    lossOut_.widget->setToolTip(tr("Your voice that did not reach the server, as the server reports it while "
                                   "you speak"));
    idle_.widget->setToolTip(tr("Since you last used keyboard or mouse, spoke, or watched a screen or camera"));

    connect(&stats_, &ConnectionStats::updated, this, [this] {
        if (isVisible())
            refresh();
    });
    dress();
}

ConnectionStatus::Row ConnectionStatus::addRow(const QString& iconName, const QString& name, bool graph) {
    Row row;
    row.iconName = iconName;
    row.widget = new QWidget;
    auto* column = new QVBoxLayout{row.widget};
    column->setContentsMargins({});
    column->setSpacing(2);
    auto* line = new QHBoxLayout;
    line->setSpacing(6);
    row.icon = new QLabel;
    row.name = new QLabel{name};
    row.value = new QLabel;
    row.value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    row.value->setTextFormat(Qt::PlainText);
    line->addWidget(row.icon);
    line->addWidget(row.name, 1);
    line->addWidget(row.value);
    column->addLayout(line);
    if (graph) {
        row.graph = new TrafficGraph;
        column->addWidget(row.graph);
    }
    this->layout()->addWidget(row.widget);
    return row;
}

void ConnectionStatus::dress() {
    auto mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setPointSizeF(font().pointSizeF());
    const auto quiet = palette().color(QPalette::PlaceholderText);
    auto bold = font();
    bold.setWeight(QFont::DemiBold);
    title_->setFont(bold);
    for (auto* row : {&lossIn_, &lossOut_, &ping_, &idle_, &filesIn_, &filesOut_, &screen_, &camera_, &videoIn_}) {
        row->icon->setPixmap(icon(row->iconName, quiet).pixmap(14, 14));
        row->value->setFont(mono);
        auto palette = row->name->palette();
        palette.setColor(QPalette::WindowText, quiet);
        row->name->setPalette(palette);
    }
    layout()->setContentsMargins(14, 12, 14, 14);
}

void ConnectionStatus::changeEvent(QEvent* event) {
    QFrame::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        dress();
}

void ConnectionStatus::popUp(QWidget* anchor) {
    refresh();
    adjustSize();
    const auto topRight = anchor->mapToGlobal(QPoint{anchor->width(), 0});
    QPoint at{topRight.x() - width(), topRight.y() - height() - 4};
    const auto* screen = anchor->screen();
    if (screen) {
        const auto room = screen->availableGeometry();
        if (at.y() < room.top())
            at.setY(anchor->mapToGlobal(QPoint{0, anchor->height()}).y() + 4);
        at.setX(std::clamp(at.x(), room.left(), std::max(room.left(), room.right() - width())));
    }
    move(at);
    show();
}

void ConnectionStatus::refresh() {
    const auto& history = stats_.history();
    const auto accent = palette().color(QPalette::Accent);
    const auto bars = [&history](auto&& value, auto&& color) {
        std::vector<TrafficGraph::Bar> result;
        for (const auto& sample : history) {
            const std::optional<double> v = value(sample);
            result.push_back({v, v ? color(*v) : QColor{}});
        }
        return result;
    };
    const auto rates = [&](auto&& value, Row& row) {
        double top = 0;
        for (const auto& sample : history)
            top = std::max(top, value(sample));
        row.graph->setBars(bars([&](const TrafficSample& s) { return std::optional<double>{value(s)}; },
                                [&](double) { return accent; }),
                           top);
    };

    lossIn_.value->setText(lossText(stats_.lossIn()));
    lossIn_.graph->setBars(bars([](const TrafficSample& s) { return lossShare(s.voiceReceived, s.voiceLost); },
                                colorOfLoss),
                           kLossTop);
    lossOut_.value->setText(lossText(stats_.lossOut()));
    lossOut_.graph->setBars(bars([](const TrafficSample& s) { return s.voiceSentLoss; }, colorOfLoss), kLossTop);

    const auto ping = stats_.ping();
    ping_.value->setText(pingText(ping));
    ping_.widget->setToolTip(connection_.pingSupported()
                                 ? tr("Time to the server and back: average and spread over the last %n pings",
                                      nullptr, static_cast<int>(ConnectionStats::kPingWindow))
                                 : tr("The server is too old to answer pings"));
    double pingTop = kPingTop;
    for (const auto& sample : history)
        pingTop = std::max(pingTop, sample.pingMs.value_or(0));
    ping_.graph->setBars(bars([](const TrafficSample& s) { return s.pingMs; },
                              [](double ms) { return colorOf(judgePing(ms)); }),
                         pingTop);

    const auto idle = stats_.idle();
    idle_.widget->setVisible(idle.has_value());
    if (idle)
        idle_.value->setText(durationText(*idle));

    const double filesIn = history.empty() ? 0 : history.back().filesInBytesPerSecond;
    const double filesOut = history.empty() ? 0 : history.back().filesOutBytesPerSecond;
    filesIn_.value->setText(rateText(filesIn));
    filesOut_.value->setText(rateText(filesOut));
    rates([](const TrafficSample& s) { return s.filesInBytesPerSecond; }, filesIn_);
    rates([](const TrafficSample& s) { return s.filesOutBytesPerSecond; }, filesOut_);

    const auto encoderText = [this](const std::string& encoder, VideoCodec codec) {
        if (encoder.empty())
            return QString{};
        return codec == VideoCodec::H264 ? tr("H.264, %1").arg(QString::fromStdString(encoder))
                                         : tr("VP9, processor");
    };
    const auto video = [&](Row& row, bool shown, double kbps, const QString& encoder) {
        row.widget->setVisible(shown);
        if (!shown)
            return;
        row.value->setText(kbpsText(kbps));
        row.value->setToolTip(encoder);
        row.name->setToolTip(encoder);
    };
    const auto last = [&history](double TrafficSample::*field) { return history.empty() ? 0.0 : history.back().*field; };
    const auto screenEncoder = encoderText(stats_.screenEncoder(), stats_.screenCodec());
    const auto cameraEncoder = encoderText(stats_.cameraEncoder(), stats_.cameraCodec());
    video(screen_, connection_.sharing(), last(&TrafficSample::screenKbps), screenEncoder);
    // How many pictures really leave shows whether this computer keeps up with what was chosen.
    if (connection_.sharing())
        screen_.value->setText(tr("%1 · %2 FPS")
                                   .arg(kbpsText(last(&TrafficSample::screenKbps)))
                                   .arg(std::lround(last(&TrafficSample::screenFps))));
    video(camera_, connection_.cameraOn(), last(&TrafficSample::cameraKbps), cameraEncoder);
    video(videoIn_, !connection_.watching().empty() || !connection_.cameras().empty(),
          last(&TrafficSample::videoInKbps), {});
    // The encoder belongs in view, not only in a tooltip.
    screen_.name->setText(screenEncoder.isEmpty() ? tr("Screen (outgoing)")
                                                  : tr("Screen (outgoing): %1").arg(screenEncoder));
    camera_.name->setText(cameraEncoder.isEmpty() ? tr("Camera (outgoing)")
                                                  : tr("Camera (outgoing): %1").arg(cameraEncoder));
    rates([](const TrafficSample& s) { return s.screenKbps; }, screen_);
    rates([](const TrafficSample& s) { return s.cameraKbps; }, camera_);
    rates([](const TrafficSample& s) { return s.videoInKbps; }, videoIn_);

    if (isVisible())
        adjustSize();
}

QString ConnectionStatus::lossText(std::optional<double> loss) {
    if (!loss)
        return QStringLiteral("–");
    return QStringLiteral("%1 %").arg(QLocale{}.toString(*loss * 100, 'f', 1));
}

QString ConnectionStatus::pingText(std::optional<PingTimes> ping) {
    if (!ping)
        return QStringLiteral("–");
    const QLocale locale;
    return tr("%1 ms ± %2").arg(locale.toString(ping->average, 'f', 0), locale.toString(ping->spread, 'f', 1));
}

QString ConnectionStatus::kbpsText(double kbps) {
    if (kbps >= 1000)
        return tr("%1 Mbit/s").arg(QLocale{}.toString(kbps / 1000, 'f', 1));
    return tr("%1 kbit/s").arg(QLocale{}.toString(kbps, 'f', 0));
}

QString ConnectionStatus::rateText(double bytesPerSecond) {
    if (bytesPerSecond <= 0)
        return QStringLiteral("–");
    return tr("%1/s").arg(QLocale{}.formattedDataSize(static_cast<qint64>(bytesPerSecond)));
}

QString ConnectionStatus::durationText(std::chrono::seconds duration) {
    const auto s = duration.count();
    return QStringLiteral("%1:%2:%3")
        .arg(s / 3600, 2, 10, QLatin1Char{'0'})
        .arg(s / 60 % 60, 2, 10, QLatin1Char{'0'})
        .arg(s % 60, 2, 10, QLatin1Char{'0'});
}

}  // namespace openspeak::app

#include <QApplication>
#include <QMainWindow>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QScrollArea>
#include <QPushButton>
#include <QLabel>
#include <QDir>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QProcess>
#include <QLibrary>
#include <QTextStream>
#include <QFile>
#include <QScrollBar>
#include <QScreen>
#include <QMouseEvent>
#include <QScroller>
#include <QSettings>
#include <QFileInfo>
#include <QTimer>
#include <functional>
#include <QRegularExpression>
#include <QSet>
#include <QMap>

static const int CARD_PADDING = 22;
static const int ICON_COLUMN_WIDTH = 54;
static const int ICON_TEXT_SPACING = 18;
static const int CARD_WIDTH = 620;

typedef QWidget* (*PageFactory)(QStackedWidget*);

// ------------------------------------------------------
// Flick-enabled scroll area
class TouchScrollArea : public QScrollArea {
public:
    TouchScrollArea(QWidget *parent = nullptr)
        : QScrollArea(parent)
    {
        setWidgetResizable(true);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setStyleSheet(
            "QScrollArea { background:#282828;  font-family:Sans; border:none; }"
            "QWidget { background:#282828; font-family:Sans; }"
            "QLabel { color:white; font-family:Sans;}"
            "QMessageBox QLabel { color:white; font-family:Sans; }"
        );

        QScroller::grabGesture(this, QScroller::LeftMouseButtonGesture);
    }
};

// ------------------------------------------------------
// Clickable card with tap-detection
class ClickableCard : public QFrame {
public:
    explicit ClickableCard(QWidget *parent = nullptr)
        : QFrame(parent)
    {
        setCursor(Qt::PointingHandCursor);
    }

    std::function<void()> onClick;

protected:
    QPoint pressPos;
    bool pressed = false;

    void mousePressEvent(QMouseEvent *event) override {
        pressed = true;
        pressPos = event->globalPos();
        QFrame::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (!pressed) return;
        pressed = false;

        QPoint delta = event->globalPos() - pressPos;
        if (delta.manhattanLength() < 6) {
            if (onClick) onClick();
        }

        QFrame::mouseReleaseEvent(event);
    }
};

// ------------------------------------------------------
QString runCommand(const QString &cmd) {
    QProcess p;
    p.start("bash", {"-c", cmd});
    p.waitForFinished(1500);
    return QString::fromUtf8(p.readAllStandardOutput());
}

// Read the currently associated Wi-Fi network, not a saved connection profile.
// Avoid triggering a Wi-Fi scan or asking for elevated permissions.
QString wifiCommandOutput(const QString &program, const QStringList &arguments) {
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForStarted(300)) return QString();
    if (!process.waitForFinished(1000)) {
        process.kill();
        process.waitForFinished(100);
        return QString();
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        return QString();
    return QString::fromUtf8(process.readAllStandardOutput());
}

QString getSSID() {
    // NetworkManager: use the in-use access point, never the profile name.
    // --rescan no prevents this status check from starting a Wi-Fi scan.
    const QString nmOutput = wifiCommandOutput(
        "nmcli", {"-t", "-e", "no", "-f", "IN-USE,SSID",
                  "device", "wifi", "list", "--rescan", "no"});
    for (const QString &line : nmOutput.split('\n')) {
        if (line.startsWith("*:")) {
            const QString ssid = line.mid(2).trimmed();
            if (!ssid.isEmpty()) return ssid;
        }
    }

    // Work without NetworkManager as well (e.g. wpa_supplicant or iwd).
    QDir netDir("/sys/class/net");
    const QStringList interfaces = netDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QStringList wifiInterfaces;
    for (const QString &iface : interfaces) {
        const QString netPath = "/sys/class/net/" + iface;
        if (!QFileInfo::exists(netPath + "/wireless") &&
            !QFileInfo::exists(netPath + "/phy80211"))
            continue;
        wifiInterfaces << iface;

        const QString link = wifiCommandOutput("iw", {"dev", iface, "link"});
        if (!link.contains("Connected to ")) continue;
        for (const QString &line : link.split('\n')) {
            const QString field = line.trimmed();
            if (field.startsWith("SSID:")) {
                const QString ssid = field.mid(5).trimmed();
                if (!ssid.isEmpty()) return ssid;
            }
        }
    }

    // Older wireless-tools drivers may only support iwgetid.
    const QString oldSSID = wifiCommandOutput("iwgetid", {"-r"}).trimmed();
    if (!oldSSID.isEmpty()) return oldSSID;

    // Last fallback for direct wpa_supplicant setups.
    for (const QString &iface : wifiInterfaces) {
        const QString status = wifiCommandOutput("wpa_cli", {"-i", iface, "status"});
        QString state, ssid;
        for (const QString &line : status.split('\n')) {
            if (line.startsWith("wpa_state=")) state = line.mid(10).trimmed();
            else if (line.startsWith("ssid=")) ssid = line.mid(5).trimmed();
        }
        if (state == "COMPLETED" && !ssid.isEmpty()) return ssid;
    }

    return "N/C";
}

QString getEthernetStatus() {
    const QDir dir("/sys/class/net");
    for (const QString &iface : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!(iface.startsWith("eth") || iface.startsWith("en"))) continue;
        const QString path = "/sys/class/net/" + iface;
        if (QFileInfo::exists(path + "/wireless") ||
            QFileInfo::exists(path + "/phy80211")) continue;
        QFile f(path + "/flags");
        if (!f.open(QIODevice::ReadOnly)) continue;
        bool ok = false;
        const uint flags = QString::fromLatin1(f.readAll()).trimmed().toUInt(&ok, 0);
        if (!ok) continue;
        if (!(flags & 1U)) return "Off";
        QFile carrier(path + "/carrier");
        if (carrier.open(QIODevice::ReadOnly) && carrier.readAll().trimmed() == "1")
            return "Connected";
        return "On (cable unplugged)";
    }
    return "No Ethernet adapter";
}

// ------------------------------------------------------
class SettingsHub : public QMainWindow {
public:
    explicit SettingsHub(const QString &initialPage = QString()) {
        QScreen *screen = QGuiApplication::primaryScreen();
        QRect avail = screen->availableGeometry();

        int w = 800;
        int h = 1280;

        if (h > avail.height()) {
            double scale = double(avail.height()) / double(h);
            w *= scale;
            h = avail.height();
        }

        resize(w, h);
        move(avail.center() - rect().center());

        setWindowTitle("⚙️Settings");

        QApplication::setFont(QFont("Noto Color Emoji"));
        setStyleSheet("background:#282828;");

        stack = new QStackedWidget(this);
        setCentralWidget(stack);

        stack->addWidget(makeMainMenu());

        // Allow desktop integrations (such as the desktop context menu) to
        // open a specific settings page without first showing the hub menu.
        // The page is created through the same plugin factory used by the
        // normal Display card.
        if (initialPage.compare("display", Qt::CaseInsensitive) == 0 ||
            initialPage.compare("visor", Qt::CaseInsensitive) == 0 ||
            initialPage.compare("bootloader", Qt::CaseInsensitive) == 0) {
            const bool bootloaderPage =
                initialPage.compare("visor", Qt::CaseInsensitive) == 0 ||
                initialPage.compare("bootloader", Qt::CaseInsensitive) == 0;
            QWidget *page = loadPage(bootloaderPage ? "visor" : "display",
                                     bootloaderPage ? "Bootloader" : "Display");
            stack->addWidget(page);
            stack->setCurrentIndex(1);
        }

        // Real device status, updated while the hub is displayed. Queries
        // are asynchronous so old tablets never freeze while a daemon wakes.
        auto *statusTimer = new QTimer(this);
        statusTimer->setInterval(1700);
        connect(statusTimer, &QTimer::timeout, this, [this]() {
            if (stack->currentIndex() == 0) refreshHubDeviceStates();
        });
        statusTimer->start();
        QTimer::singleShot(200, this, [this]() { refreshHubDeviceStates(); });
    }

protected:
    void keyPressEvent(QKeyEvent *e) override {
        if (e->key() == Qt::Key_Backspace && stack->currentIndex() != 0)
            stack->setCurrentIndex(0);

        QMainWindow::keyPressEvent(e);
    }

private:
    QStackedWidget *stack;
    QLabel *wirelessStatusLabel = nullptr;
    QMap<QString, QLabel*> hubStatusLabels;
    QSet<QString> hubProbesInFlight;

    void setHubStatus(const QString &key, const QString &text) {
        if (QLabel *label = hubStatusLabels.value(key, nullptr))
            if (label->text() != text) label->setText(text);
    }

    void runHubProbe(const QString &key, const QString &program,
                     const QStringList &args,
                     const std::function<void(const QString &, bool)> &done) {
        if (hubProbesInFlight.contains(key)) return;
        hubProbesInFlight.insert(key);
        auto *p = new QProcess(this);
        connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, [this, p, key, done](int code, QProcess::ExitStatus exitStatus) {
            hubProbesInFlight.remove(key);
            done(QString::fromUtf8(p->readAllStandardOutput()).trimmed(),
                 code == 0 && exitStatus == QProcess::NormalExit);
            p->deleteLater();
        });
        connect(p, &QProcess::errorOccurred, this,
                [this, p, key, done](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                hubProbesInFlight.remove(key);
                done({}, false);
                p->deleteLater();
            }
        });
        p->start(program, args);
        QTimer::singleShot(4000, p, [p]() {
            if (p->state() != QProcess::NotRunning) p->kill();
        });
    }

    void refreshHubDeviceStates() {
        setHubStatus("Ethernet", getEthernetStatus());
        QSettings cfg(QDir::homePath() + "/.config/Alternix/osm-settings.conf",
                      QSettings::IniFormat);
        const bool loc = cfg.value("Location/enabled", true).toBool();
        setHubStatus("Location", loc ? "On" : "Off");

        runHubProbe("wifi-radio", "nmcli", {"radio", "wifi"},
                    [this](const QString &out, bool ok) {
            if (!ok) { setHubStatus("Wireless", "Unavailable"); return; }
            if (out == "disabled") { setHubStatus("Wireless", "Off"); return; }
            if (out != "enabled") { setHubStatus("Wireless", "Unavailable"); return; }
            runHubProbe("wifi-ssid", "nmcli",
                        {"-t", "-f", "IN-USE,SSID", "device", "wifi", "list", "--rescan", "no"},
                        [this](const QString &out, bool ok) {
                if (!ok) { setHubStatus("Wireless", "On"); return; }
                for (const QString &line : out.split('\n')) {
                    if (line.startsWith("*:")) {
                        setHubStatus("Wireless", line.mid(2).trimmed());
                        return;
                    }
                }
                setHubStatus("Wireless", "On (not connected)");
            });
        });
        runHubProbe("bluetooth", "bluetoothctl", {"show"},
                    [this](const QString &out, bool ok) {
            if (!ok || !out.contains("Powered:", Qt::CaseInsensitive)) {
                setHubStatus("Bluetooth", "No usable adapter"); return;
            }
            const bool on = QRegularExpression(R"(Powered:\s*yes)",
                              QRegularExpression::CaseInsensitiveOption).match(out).hasMatch();
            setHubStatus("Bluetooth", on ? "On" : "Off");
        });
        runHubProbe("mobile-list", "mmcli", {"-L"},
                    [this](const QString &out, bool ok) {
            auto m = QRegularExpression(R"(/Modem/(\d+))").match(out);
            if (!ok || !m.hasMatch()) {
                setHubStatus("Mobile Network", "No modem"); return;
            }
            runHubProbe("mobile-state", "mmcli", {"-m", m.captured(1)},
                        [this](const QString &text, bool valid) {
                auto st = QRegularExpression(R"((?:^|\n)[^\n]*state:\s*'?([^'\n]+))",
                                  QRegularExpression::CaseInsensitiveOption).match(text);
                if (!valid || !st.hasMatch()) {
                    setHubStatus("Mobile Network", "Unavailable"); return;
                }
                const QString state = st.captured(1).trimmed().toLower();
                const bool on = state.startsWith("connected") || state.startsWith("registered") ||
                                state.startsWith("enabled") || state.startsWith("searching");
                setHubStatus("Mobile Network", on ? "On" : "Off");
            });
        });
    }


    // ------------------------------------------------------
    QWidget *makeMainMenu() {
        QString ssid = getSSID();
        QString eth  = getEthernetStatus();

        struct Row { QString icon, title, sub, module; };

        QList<Row> list = {
            {"🛜", "Wireless", ssid, "wifi"},
            {"🔃", "Bluetooth", "Bluetooth Settings", "bluetooth"},
            {"📶", "Mobile Network", "Cellular, APN, Roaming", "mobile"},
            {"🔗", "Ethernet", eth, "ethernet"},
            {"🕸️", "Reticulum", "Encrypted Mesh Network", "reticulum"},
            {"📍", "Location", "GPS, Geolocation Services", "location"},
            {"🕒", "Date & Time", "Clock, Time Zones, Synchronisation", "date-time"},
            {"🖥️", "Display", "Brightness, Sleep, Screen Info", "display"},
            {"🎨", "UI", "Font Size, Wallpaper", "ui"},
            {"🧭", "Bootloader", "Boot menu & firmware settings", "visor"},
            {"🔊", "Sounds", "Output, Volume Levels", "sound"},
            {"🔋", "Battery", "Battery Level & Charging", "battery"},
            {"💾", "Storage", "Space, Usage & Cleanup", "storage"},
            {"📦", "Installed Applications", "apt, flatpak, snap", "apps"},
            {"🎮", "Emulation", "Android & Windows", "emulation"},
            {"🔐", "Security", "Lockscreen, Passwords, Firewall", "security"},
            {"👤", "Account Info", "User Account Stats", "accounts"},
            {"💽", "Kernel", "System Drivers & Kernel", "kernel"},
            {"⚙️", "System", "Device, OS, Hardware", "system"}
        };

        TouchScrollArea *scroll = new TouchScrollArea;

        QWidget *inner = new QWidget;
        QVBoxLayout *col = new QVBoxLayout(inner);
        col->setContentsMargins(40, 40, 40, 40);
        col->setSpacing(28);
        col->setAlignment(Qt::AlignTop | Qt::AlignHCenter);

        for (auto &r : list) {
            ClickableCard *card = makeCard(r.icon, r.title, r.sub);

            card->setMinimumWidth(CARD_WIDTH);
            card->setMaximumWidth(CARD_WIDTH);

            card->onClick = [this, r]() {
                QWidget *p = loadPage(r.module, r.title);

                if (stack->count() > 1)
                    stack->removeWidget(stack->widget(1));

                stack->addWidget(p);
                stack->setCurrentIndex(1);
            };

            col->addWidget(card, 0, Qt::AlignHCenter);
        }

        col->addStretch();
        scroll->setWidget(inner);
        return scroll;
    }

    // ------------------------------------------------------
    ClickableCard *makeCard(const QString &icon,
                            const QString &title,
                            const QString &sub)
    {
        ClickableCard *card = new ClickableCard;
        card->setFixedHeight(130);

        QHBoxLayout *row = new QHBoxLayout(card);
        row->setContentsMargins(CARD_PADDING, 10, CARD_PADDING, 10);
        row->setSpacing(ICON_TEXT_SPACING);
        row->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

        // Icon
        QWidget *iconWrapper = new QWidget;
        iconWrapper->setFixedWidth(ICON_COLUMN_WIDTH);
        QVBoxLayout *iconCol = new QVBoxLayout(iconWrapper);
        iconCol->setContentsMargins(0, 0, 0, 0);
        iconCol->setAlignment(Qt::AlignCenter);

        QLabel *ico = new QLabel(icon);
        ico->setStyleSheet("font-size:48px; color:white;");
        ico->setAlignment(Qt::AlignCenter);
        iconCol->addWidget(ico);

        // Text
        QWidget *textWrapper = new QWidget;
        QVBoxLayout *textCol = new QVBoxLayout(textWrapper);
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(0);
        textCol->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

        QLabel *ttl = new QLabel(title);
        ttl->setStyleSheet("font-size:30px; font-weight:bold; color:white;");

        QLabel *subt = new QLabel(sub);
        subt->setStyleSheet("font-size:22px; color:#bbbbbb;");
        if (title == "Wireless") wirelessStatusLabel = subt;
        if (title == "Wireless" || title == "Bluetooth" ||
            title == "Mobile Network" || title == "Ethernet" || title == "Location")
            hubStatusLabels[title] = subt;

        textCol->addWidget(ttl);
        textCol->addWidget(subt);

        row->addWidget(iconWrapper);
        row->addWidget(textWrapper, 1);

        // Card style
        card->setStyleSheet(
            "ClickableCard {"
            " background:#303030;"
            " border:3px dashed #777;"
            " border-radius:12px;"
            "}"
            "ClickableCard:hover { background:#3b3b3b; }"
            "ClickableCard:pressed { background:#505050; }"
        );

        return card;
    }

    // ------------------------------------------------------
    QWidget *loadPage(const QString &module, const QString &title)
    {
        QString path = QString("/usr/local/bin/%1.so").arg(module);
        QLibrary lib(path);

        // Try to load the module page
        if (lib.load()) {
            PageFactory factory = (PageFactory)lib.resolve("make_page");
            if (factory)
                return factory(stack);
        }

        //
        // FALLBACK PAGE — NOT IMPLEMENTED YET
        //
        QWidget *p = new QWidget;
        p->setStyleSheet("background:#282828;");

        QVBoxLayout *v = new QVBoxLayout(p);
        v->setContentsMargins(24, 24, 24, 24);
        v->setSpacing(20);
        v->setAlignment(Qt::AlignTop);

        // Title
        QLabel *lbl = new QLabel(title);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setStyleSheet("font-size:32px; color:white; font-weight:bold;");
        v->addWidget(lbl);

        // Message
        QLabel *msg = new QLabel("This Settings Feature has not been implemented yet.");
        msg->setAlignment(Qt::AlignCenter);
        msg->setStyleSheet("font-size:24px; color:#bbbbbb;");
        v->addWidget(msg);

        v->addStretch(1);

        // Penguin image
        QLabel *peng = new QLabel;
        QString penguinPath = QDir::homePath() + "/.config/qtile/images/Alternix_unknown.png";
        QPixmap px(penguinPath);

        peng->setPixmap(px.scaled(460, 460, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        peng->setAlignment(Qt::AlignRight);
        v->addWidget(peng, 0, Qt::AlignCenter);

        v->addSpacing(20);

        // NEW BACK BUTTON with Unicode arrow
        QPushButton *back = new QPushButton("❮");
        back->setFixedSize(200, 70);
        back->setStyleSheet(
            "QPushButton {"
            " background:#505050;"
            " color:white;"
            " font-size:36px;"
            " font-weight:bold;"
            " border:none;"
            " border-radius:16px;"
            "}"
            "QPushButton:hover { background:#5c5c5c; }"
            "QPushButton:pressed { background:#666; }"
        );

        QObject::connect(back, &QPushButton::clicked,
                         [this]() { stack->setCurrentIndex(0); });

        v->addWidget(back, 0, Qt::AlignCenter);

        v->addStretch();

        return p;
    }
};

// ------------------------------------------------------
int main(int argc, char *argv[]) {
    QApplication a(argc, argv);

    // Apply saved settings font size before any widgets are created
    {
        QString cfgPath = QDir::homePath() + "/.config/Alternix/osm-settings.conf";
        QSettings cfg(cfgPath, QSettings::IniFormat);
        // Default: 18pt on narrow screens (≤720px), 22pt otherwise
        QScreen *scr = QGuiApplication::primaryScreen();
        int defaultPt = (scr && scr->size().width() <= 720) ? 18 : 22;
        int pt = cfg.value("UI/SettingsFontSize", defaultPt).toInt();
        pt = qBound(14, pt, 36);
        QFont f = a.font();
        f.setPointSize(pt);
        a.setFont(f);
    }

    QString initialPage;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == "--page" && i + 1 < argc) {
            initialPage = QString::fromLocal8Bit(argv[++i]);
        } else if (arg.startsWith("--page=")) {
            initialPage = arg.mid(7);
        }
    }

    SettingsHub w(initialPage);
    w.show();

    return a.exec();
}

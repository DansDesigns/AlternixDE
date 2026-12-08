#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QStandardPaths>
#include <QScrollArea>
#include <QScroller>
#include <QFrame>
#include <QStackedWidget>
#include <QProcess>
#include <QMessageBox>
#include <QFile>
#include <QSaveFile>
#include <QDateTime>
#include <QDir>
#include <QTextStream>
#include <QMap>
#include <QScreen>
#include <QGuiApplication>
#include <QSizePolicy>
#include <QTimer>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>
#include <functional>
#include <csignal>
#include <unistd.h>

// -----------------------------------------------------
// Alternix compact button style (same as Security/Storage)
// -----------------------------------------------------
static QString altBtnStyle(const QString &txtColor)
{
    return QString(
        "QPushButton {"
        " background:#444444;"
        " color:%1;"
        " border:1px solid #222222;"
        " border-radius:16px;"
        " font-size:22px;"
        " font-weight:bold;"

        " padding:6px 16px;"
        "}"
        "QPushButton:hover { background:#555555; }"
        "QPushButton:pressed { background:#333333; }"
    ).arg(txtColor);
}

static QPushButton* makeBtn(const QString &txt, const QString &color = "white")
{
    QPushButton *b = new QPushButton(txt);
    b->setStyleSheet(altBtnStyle(color));
    b->setMinimumSize(140, 54);
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return b;
}

static QString altBtnBright()
{
    return
    "QPushButton {"
    " background:#33aaff;"
    " color:white;"
    " border:0px;"
    " border-radius:16px;"
    " font-size:22px;"
    " font-weight:bold;"
    " padding:6px 18px;"
    "}"
    "QPushButton:hover { background:#55bbff; }"
    "QPushButton:pressed { background:#2299dd; }";
}

// -----------------------------------------------------
// Simple CONFIG helpers (same file as Security)
// -----------------------------------------------------
static QString cfgFile()
{
    return QDir::homePath() + "/.config/Alternix/osm-settings.conf";
}

static QMap<QString,QString> loadCfg()
{
    QMap<QString,QString> map;
    QFile f(cfgFile());
    if (!f.exists()) return map;

    if (f.open(QFile::ReadOnly))
    {
        QTextStream s(&f);
        while (!s.atEnd())
        {
            QString line = s.readLine().trimmed();
            if (line.startsWith("#") || !line.contains("="))
                continue;
            QStringList parts = line.split("=");
            if (parts.size() == 2)
                map[parts[0].trimmed()] = parts[1].trimmed();
        }
    }
    return map;
}

static void saveCfg(const QMap<QString,QString> &map)
{
    QDir().mkpath(QDir::homePath() + "/.config/Alternix");
    QSaveFile f(cfgFile());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return;
    QTextStream s(&f);
    for (auto it = map.begin(); it != map.end(); ++it)
        s << it.key() << "=" << it.value() << "\n";
    s.flush();
    f.commit();
}

// Tiny single-value files (e.g. the rotate-invert flag) that don't need
// the full key=value config format.
static QByteArray readSmallFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QByteArray();
    return f.readAll();
}

static void writeSmallFile(const QString &path, const QString &content)
{
    QDir().mkpath(QDir::homePath() + "/.config/Alternix");
    QFile f(path);
    if (f.open(QFile::WriteOnly | QFile::Truncate))
        f.write(content.toUtf8());
}

// -----------------------------------------------------
// Simple ON/OFF pill toggle (same as Security BoolPillToggle)
// -----------------------------------------------------
class BoolPillToggle : public QPushButton
{
public:
    explicit BoolPillToggle(bool initial = false, QWidget *parent = nullptr)
        : QPushButton(parent), m_state(initial)
    {
        setFixedSize(140, 50);
        updateStyle();
    }

    void toggle()
    {
        m_state = !m_state;
        updateStyle();
    }

    void setState(bool on)
    {
        m_state = on;
        updateStyle();
    }

    bool isOn() const { return m_state; }

private:
    bool m_state;

    void updateStyle()
    {
        if (m_state) {
            setStyleSheet(
                "QPushButton {"
                " background:#2ecc71;"
                " border-radius:25px;"
                " color:white;"
                " font-size:22px;"
                " padding:4px 16px;"
                "}"
            );
            setText("");
        } else {
            setStyleSheet(
                "QPushButton {"
                " background:#666666;"
                " border-radius:25px;"
                " color:white;"
                " font-size:22px;"
                " padding:4px 16px;"
                "}"
            );
            setText("Disabled");
        }
    }
};

// -----------------------------------------------------
// Timeout multi-state pill (6 states in greyscale)
// -----------------------------------------------------
class TimeoutPill : public QPushButton
{
public:
    explicit TimeoutPill(int initial = 0, QWidget *parent = nullptr)
        : QPushButton(parent), m_state(initial)
    {
        setFixedSize(180, 50);   // fixed width as requested
        updateStyle();
    }

    void advance()
    {
        m_custom = 0;   // stepping through presets leaves custom mode
        m_state = (m_state + 1) % 6;
        updateStyle();
    }

    // Custom timeout in seconds; 0 means a preset is active.
    void setCustomSeconds(int secs)
    {
        m_custom = secs > 0 ? secs : 0;
        updateStyle();
    }

    int customSeconds() const { return m_custom; }

    // Preset state whose duration is closest to secs. Used so a helper that
    // does not know about custom times still enforces something close.
    static int nearestStateForSeconds(int secs)
    {
        int best = 0;
        for (int st = 0; st <= 4; ++st)
            if (qAbs(secondsForState(st) - secs) < qAbs(secondsForState(best) - secs)) best = st;
        return best;
    }

    static QString formatSeconds(int secs)
    {
        const int h = secs / 3600, m = (secs % 3600) / 60, sec = secs % 60;
        QString out;
        if (h) out += QString::number(h) + "h ";
        if (m) out += QString::number(m) + "m ";
        if (sec || out.isEmpty()) out += QString::number(sec) + "s";
        return out.trimmed();
    }

    void setState(int s)
    {
        if (s < 0 || s > 5) s = 0;
        m_state = s;
        updateStyle();
    }

    int state() const { return m_state; }

    static QString labelForState(int s)
    {
        switch (s) {
        case 0: return "5s";
        case 1: return "10s";
        case 2: return "15s";
        case 3: return "30s";
        case 4: return "1m";
        case 5: return "Never";
        }
        return "5s";
    }

    static int secondsForState(int s)
    {
        switch (s) {
        case 0: return 5;
        case 1: return 10;
        case 2: return 15;
        case 3: return 30;
        case 4: return 60;
        case 5: return 0;   // 0 = never
        }
        return 5;
    }

private:
    int m_state;
    int m_custom = 0;

    void updateStyle()
    {
        QString color;
        switch (m_state) {
        case 0: color = "#555555"; break; // 5s
        case 1: color = "#666666"; break; // 10s
        case 2: color = "#777777"; break; // 15s
        case 3: color = "#888888"; break; // 30s
        case 4: color = "#AAAAAA"; break; // 1m
        case 5: color = "#CCCCCC"; break; // Never
        default: color = "#555555"; break;
        }
        if (m_custom > 0) color = "#3b78b4";   // custom time

        setStyleSheet(
            QString(
                "QPushButton {"
                " background:%1;"
                " border-radius:25px;"
                " color:white;"
                " font-size:22px;"
                " padding:4px 16px;"
                "}"
            ).arg(color)
        );
        setText(m_custom > 0 ? formatSeconds(m_custom) : labelForState(m_state));
    }
};

// -----------------------------------------------------
// Auto-Rotate helpers (shared script dir/pidfile with osm-notify)
// -----------------------------------------------------
static QString rotateScriptDir()
{
    return QDir::homePath() + "/.config/Alternix/scripts";
}

static QString rotatePidPath()
{
    return QDir::homePath() + "/.config/Alternix/rotate-monitor.pid";
}

static QString rotateInvertPath()
{
    return QDir::homePath() + "/.config/Alternix/rotate-invert";
}

// A pidfile alone is not evidence of a live monitor: failed starts and
// unclean shutdowns can leave one behind.
static bool rotateMonitorRunning()
{
    QFile f(rotatePidPath());
    if (!f.open(QIODevice::ReadOnly)) return false;
    bool ok = false;
    const qlonglong pid = QString::fromUtf8(f.readAll()).trimmed().toLongLong(&ok);
    if (!ok || pid <= 1) return false;
    const QString cmdlinePath = QString("/proc/%1/cmdline").arg(pid);
    const QByteArray command = readSmallFile(cmdlinePath);
    if (!command.contains("alternix-rotate-monitor.sh")) return false;
    return QString::fromUtf8(readSmallFile(
        QDir::homePath() + "/.config/Alternix/rotate-monitor.ready")).trimmed()
        == QString::number(pid);
}

// A process' /proc/comm name is limited to 15 characters on Linux;
// 'iio-sensor-proxy' has 16, so `pgrep -x iio-sensor-proxy` is unreliable.
static bool rotationProxyRunning()
{
    QProcess p;
    p.start("pgrep", {"-f", "(^|/)iio-sensor-proxy([[:space:]]|$)"});
    if (!p.waitForFinished(1000)) {
        p.kill();
        p.waitForFinished(200);
        return false;
    }
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

// Read IIO information only; do not touch drivers or permissions on page load.
struct RotateSensorInfo {
    QString name;
    QString driver;
    bool found = false;
};

static RotateSensorInfo readRotateSensorInfo()
{
    RotateSensorInfo info;
    const QDir devices("/sys/bus/iio/devices");
    const QStringList names = devices.entryList({"iio:device*"},
                                                QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : names) {
        const QString base = devices.filePath(name);
        // A generic IIO device (for instance an ALS sensor) is NOT
        // necessarily an accelerometer.
        if (!QFile::exists(base + "/in_accel_x_raw") &&
            !QFile::exists(base + "/in_accel_x_input") &&
            !QFile::exists(base + "/scan_elements/in_accel_x_en"))
            continue;

        info.found = true;
        info.name = QString::fromUtf8(readSmallFile(base + "/name")).trimmed();
        if (info.name.isEmpty()) info.name = name;
        const QFileInfo driverLink(base + "/device/driver");
        if (driverLink.isSymLink())
            info.driver = QFileInfo(driverLink.symLinkTarget()).fileName();
        return info;
    }
    return info;
}

// Spinner frames — same Braille rotation used by the WiFi/Bluetooth
// refresh buttons.
static const char* const ROTATE_SPIN_FRAMES[] = {
    "⠋","⠙","⠹","⠸","⠼","⠴","⠦","⠧","⠇","⠏"
};
static const int ROTATE_SPIN_COUNT = 10;

struct RotateCommandResult {
    QString standardOutput;
    QString standardError;
    int exitCode = -1;
    bool started = false;
    bool timedOut = false;
};

// Pass the script path as a bash ARGUMENT, not through `bash -c` (which
// interprets paths and shell metacharacters). Retain stderr and exit status.
static RotateCommandResult runRotateCmdAnimated(const QString &script,
                                                 int timeoutMs,
                                                 const std::function<void()> &tick,
                                                 bool elevated = false)
{
    RotateCommandResult result;
    if (!QFileInfo::exists(script)) {
        result.standardError = "Rotation setup script is missing: " + script;
        return result;
    }

    QProcess p;
    if (elevated) {
        const QString osmSudo = QStandardPaths::findExecutable("osm-sudo");
        if (osmSudo.isEmpty()) {
            result.standardError = "osm-sudo was not found. Administrator setup requires Alternix pattern/PIN authorisation.";
            return result;
        }
        p.start(osmSudo, {"bash", script});
    } else {
        p.start("bash", {script});
    }
    if (!p.waitForStarted(2500)) {
        result.standardError = "Could not start rotation setup: " + p.errorString();
        return result;
    }
    result.started = true;

    QElapsedTimer elapsed;
    elapsed.start();
    while (p.state() != QProcess::NotRunning) {
        if (p.waitForFinished(80)) break;
        if (elapsed.elapsed() >= timeoutMs) {
            result.timedOut = true;
            p.kill();
            p.waitForFinished(500);
            break;
        }
        if (tick) tick();
        QCoreApplication::processEvents();
    }

    result.standardOutput = QString::fromUtf8(p.readAllStandardOutput());
    result.standardError = QString::fromUtf8(p.readAllStandardError()).trimmed();
    if (!result.timedOut && p.exitStatus() == QProcess::NormalExit)
        result.exitCode = p.exitCode();
    return result;
}

// The setup script supplies KEY=VALUE results. If it fails or is absent,
// report the actual error instead of presenting 'no sensor' as a diagnosis.
static QMap<QString, QString> runRotateScan(bool elevated,
                                             const std::function<void(int)> &tick = {})
{
    QMap<QString, QString> result;
    const QString script = rotateScriptDir() + "/alternix-rotate-setup.sh";

    int frame = 0;
    const RotateCommandResult cmd = runRotateCmdAnimated(script, elevated ? 90000 : 25000, [&]() {
        frame = (frame + 1) % ROTATE_SPIN_COUNT;
        if (tick) tick(frame);
    }, elevated);

    for (const QString &raw : cmd.standardOutput.split('\n')) {
        const QString line = raw.trimmed();
        const int eq = line.indexOf('=');
        if (eq <= 0) continue;
        const QString key = line.left(eq).trimmed();
        if (key.isEmpty() || key.contains(' ')) continue;
        result[key] = line.mid(eq + 1).trimmed();
    }

    if (!cmd.started || cmd.timedOut || cmd.exitCode != 0 || result.isEmpty()) {
        QString problem;
        if (!cmd.started) problem = "Rotation setup could not start";
        else if (cmd.timedOut) problem = elevated ? "Administrator setup timed out after 90 seconds" : "Sensor scan timed out after 25 seconds";
        else if (cmd.exitCode != 0)
            problem = QString("Rotation setup failed (exit code %1)").arg(cmd.exitCode);
        else problem = "Rotation setup returned no sensor information";

        const QString existing = result.value("REASON");
        result["REASON"] = existing.isEmpty() ? problem : existing + "; " + problem;
        const QString stderrText = cmd.standardError.left(1200);
        if (!stderrText.isEmpty()) {
            const QString existingHint = result.value("HINT");
            result["HINT"] = existingHint.isEmpty()
                ? stderrText : existingHint + "\n" + stderrText;
        }
    }
    return result;
}

// -----------------------------------------------------
// DisplayPage
// -----------------------------------------------------
class DisplayPage : public QWidget
{
public:
    explicit DisplayPage(QStackedWidget *stack)
        : QWidget(stack), m_stack(stack)
    {
        setStyleSheet("background:#282828; color:white; font-family:Sans;");
        // Match the Wi-Fi page's effective minimum width (700px), while
        // allowing the settings cards inside the scroll area to use all
        // available width instead of imposing their own larger minimums.
        setMinimumWidth(700);

        cfg = loadCfg();

        QVBoxLayout *root = new QVBoxLayout(this);
        root->setContentsMargins(40, 40, 40, 40);
        root->setSpacing(10);

        QLabel *title = new QLabel("Display");
        title->setAlignment(Qt::AlignCenter);
        title->setStyleSheet("font-size:42px; font-weight:bold;");
        root->addWidget(title);

        // Scroll area
        QScrollArea *scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        // Keep pen and mouse clicks available for controls; touch gestures
        // scroll the settings page without stealing stylus button events.
        QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);

        QWidget *wrap = new QWidget(scroll);
        wrap->setMinimumWidth(0);
        wrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        QVBoxLayout *wrapLay = new QVBoxLayout(wrap);
        wrapLay->setSpacing(10);
        wrapLay->setContentsMargins(0, 0, 0, 0);

        QFrame *outer = new QFrame(wrap);
        outer->setMinimumWidth(0);
        outer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        outer->setStyleSheet("QFrame { background:#3a3a3a; border-radius:40px; }");
        QVBoxLayout *outerLay = new QVBoxLayout(outer);
        // Wi-Fi places its cards directly in the scroll area. Keep the
        // Display background frame, but remove its oversized inner gutter.
        outerLay->setContentsMargins(25, 20, 25, 20);
        outerLay->setSpacing(20);

        // Nightlight (BoolPill)
        outerLay->addWidget(makeNightlightRow());

        // Idle display power-off and hardware lid-switch policy.
        outerLay->addWidget(makeSleepTimeoutRow());
        outerLay->addWidget(makeLidSwitchCard());

        // Adaptive Brightness (BoolPill)
        outerLay->addWidget(makeAdaptiveRow());

        // Boot animation toggle (BoolPill)
        outerLay->addWidget(makeBootRow());

        // Auto-Rotate (BoolPill) + rotation sensor detection/setup
        outerLay->addWidget(makeAutoRotateRow());
        outerLay->addWidget(makeRotationSensorCard());

        // Wacom AES, libinput stylus and integrated touchscreen settings.
        outerLay->addWidget(makeTouchPenCard());

        // Multi-monitor configuration and live screen information.
        outerLay->addWidget(makeMonitorSettingsCard());
        outerLay->addWidget(makeScreenInfoCard());

        wrapLay->addWidget(outer);
        wrapLay->addStretch();

        scroll->setWidget(wrap);
        root->addWidget(scroll);

        // Back button
        QPushButton *back = makeBtn("❮");
        back->setFixedSize(140, 60);
        connect(back, &QPushButton::clicked, this, [this]() {
            if (m_stack)
                m_stack->setCurrentIndex(0);
        });
        root->addWidget(back, 0, Qt::AlignCenter);

        // The session helper retains the lid inhibitor and X11 policy even
        // after this settings page is closed. Never run the GUI as root.
        QTimer::singleShot(0, this, [this] { ensureDisplayPowerService(); });
        QTimer *backendStatusTimer = new QTimer(this);
        backendStatusTimer->setInterval(3200);
        connect(backendStatusTimer, &QTimer::timeout, this,
                [this] { refreshDisplayPowerStatus(); });
        backendStatusTimer->start();
    }

private:
    QStackedWidget *m_stack = nullptr;
    QMap<QString,QString> cfg;

    BoolPillToggle *m_nightlightPill = nullptr;
    BoolPillToggle *m_adaptivePill   = nullptr;
    BoolPillToggle *m_bootPill       = nullptr;
    TimeoutPill    *m_timeoutPill    = nullptr;
    QLabel *m_timeoutStatusLabel = nullptr;
    QComboBox *m_lidActionCombo = nullptr;
    QLabel *m_lidStatusLabel = nullptr;
    QPushButton *m_lidDetectButton = nullptr;
    QPushButton *m_lidRestartButton = nullptr;

    BoolPillToggle *m_autoRotatePill = nullptr;
    BoolPillToggle *m_invertPill     = nullptr;
    QLabel *m_sensorFoundLabel  = nullptr;
    QLabel *m_sensorNameLabel   = nullptr;
    QLabel *m_sensorDriverLabel = nullptr;
    QLabel *m_sensorProxyLabel  = nullptr;
    QLabel *m_sensorCapabilityLabel = nullptr;
    QLabel *m_sensorOrientLabel = nullptr;
    QLabel *m_sensorHintLabel   = nullptr;
    QPushButton *m_scanBtn      = nullptr;
    QPushButton *m_adminSetupBtn = nullptr;

    QComboBox *m_penCombo = nullptr;
    QComboBox *m_penPressureCombo = nullptr;
    QComboBox *m_penButton1Combo = nullptr;
    QComboBox *m_penButton2Combo = nullptr;
    QComboBox *m_penOutputCombo = nullptr;
    BoolPillToggle *m_touchEnabledPill = nullptr;
    QLabel *m_penStatusLabel = nullptr;
    QLabel *m_penHardwareLabel = nullptr;
    QPushButton *m_penScanBtn = nullptr;
    QPushButton *m_penApplyBtn = nullptr;

    // XRandR-backed controls for physical display outputs.
    struct MonitorControls {
        QString name;
        QCheckBox *enabled = nullptr;
        QCheckBox *primary = nullptr;
        QComboBox *resolution = nullptr;
        QComboBox *position = nullptr;
    };
    QWidget *m_monitorRows = nullptr;
    QVBoxLayout *m_monitorRowsLayout = nullptr;
    QLabel *m_monitorStatusLabel = nullptr;
    QPushButton *m_monitorRefreshButton = nullptr;
    QPushButton *m_monitorApplyButton = nullptr;
    QList<MonitorControls> m_monitorControls;

    // ------------- config helpers (local) -------------
    QString readCfg(const QString &k, const QString &def = QString()) const
    {
        return cfg.contains(k) ? cfg.value(k) : def;
    }

    bool readCfgBool(const QString &k, bool def = false) const
    {
        QString v = readCfg(k, def ? "true" : "false");
        return (v == "true");
    }

    void writeCfg(const QString &k, const QString &v)
    {
        // Merge against disk before writing so changes made by other
        // settings pages/processes are not accidentally overwritten.
        cfg = loadCfg();
        cfg[k] = v;
        saveCfg(cfg);
    }

    // ------------- rows -------------------------------
    QWidget *makeNightlightRow()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");

        QHBoxLayout *lay = new QHBoxLayout(card);
        lay->setContentsMargins(20, 16, 20, 16);
        lay->setSpacing(20);

        QLabel *lbl = new QLabel("Nightlight");
        lbl->setStyleSheet("font-size:30px; font-weight:bold;");
        lay->addWidget(lbl);

        lay->addStretch();

        bool on = readCfgBool("display_nightlight", false);
        m_nightlightPill = new BoolPillToggle(on, card);
        lay->addWidget(m_nightlightPill);

        connect(m_nightlightPill, &QPushButton::clicked, this, [this]() {
            m_nightlightPill->toggle();
            bool state = m_nightlightPill->isOn();
            writeCfg("display_nightlight", state ? "true" : "false");
            // Placeholder: actual nightlight overlay can be applied later
        });

        return card;
    }

    QWidget *makeSleepTimeoutRow()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");

        QVBoxLayout *v = new QVBoxLayout(card);
        v->setContentsMargins(20, 16, 20, 16);
        v->setSpacing(9);
        QLabel *lbl = new QLabel("Screen Timeout", card);
        lbl->setStyleSheet("font-size:30px; font-weight:bold;");
        v->addWidget(lbl);

        QHBoxLayout *lay = new QHBoxLayout();
        lay->setSpacing(16);

        // Default is 1 minute (state 4). Seed it so the background service,
        // which reads the same config, agrees before the user touches anything.
        if (!cfg.contains("display_sleep_timeout")) writeCfg("display_sleep_timeout", "4");
        int st = readCfg("display_sleep_timeout", "4").toInt();
        if (st < 0 || st > 5) st = 4;
        int custom = readCfg("display_sleep_timeout_custom", "0").toInt();
        if (custom < 5 || custom > 86400) custom = 0;
        m_timeoutPill = new TimeoutPill(st, card);
        m_timeoutPill->setCustomSeconds(custom);
        lay->addWidget(m_timeoutPill);
        QPushButton *customBtn = makeBtn("Custom");
        customBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        customBtn->setFixedWidth(140);
        lay->addWidget(customBtn);
        lay->addStretch();
        v->addLayout(lay);

        // Custom time entry (hidden until Custom is pressed or a custom time is active).
        QWidget *customRow = new QWidget(card);
        customRow->setMinimumWidth(0);
        customRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        customRow->setStyleSheet("QWidget { background:transparent; }"
                                 "QLabel { font-size:22px; }"
                                 "QSpinBox { font-size:24px; min-height:50px; min-width:110px;"
                                 " background:#333333; color:white; border-radius:12px; padding:0 10px; }"
                                 "QSpinBox::up-button, QSpinBox::down-button { width:44px; }");
        QHBoxLayout *customLay = new QHBoxLayout(customRow);
        customLay->setContentsMargins(0, 0, 0, 0);
        customLay->setSpacing(12);
        QSpinBox *minSpin = new QSpinBox(customRow);
        minSpin->setRange(0, 1440);
        QSpinBox *secSpin = new QSpinBox(customRow);
        secSpin->setRange(0, 59);
        const int shown = custom > 0 ? custom
                        : (TimeoutPill::secondsForState(st) > 0 ? TimeoutPill::secondsForState(st) : 60);
        minSpin->setValue(shown / 60);
        secSpin->setValue(shown % 60);
        QPushButton *setBtn = makeBtn("Set");
        setBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setBtn->setFixedWidth(120);
        customLay->addStretch();
        customLay->addWidget(minSpin);
        customLay->addWidget(new QLabel("min", customRow));
        customLay->addWidget(secSpin);
        customLay->addWidget(new QLabel("sec", customRow));
        customLay->addWidget(setBtn);
        customRow->setVisible(custom > 0);
        v->addWidget(customRow);

        m_timeoutStatusLabel = new QLabel("Changes the actual X11 idle blanking and DPMS timers.", card);
        m_timeoutStatusLabel->setStyleSheet("font-size:18px; color:#dedede;");
        m_timeoutStatusLabel->setWordWrap(true);
        v->addWidget(m_timeoutStatusLabel);
        if (custom > 0) applyTimeoutSeconds(custom);
        else applyTimeoutState(st);

        connect(m_timeoutPill, &QPushButton::clicked, this, [this]() {
            m_timeoutPill->advance();
            const int state = m_timeoutPill->state();
            writeCfg("display_sleep_timeout", QString::number(state));
            writeCfg("display_sleep_timeout_custom", "0");
            applyTimeoutState(state);
            ensureDisplayPowerService();
        });
        connect(customBtn, &QPushButton::clicked, this, [customRow]() {
            customRow->setVisible(!customRow->isVisible());
        });
        connect(setBtn, &QPushButton::clicked, this, [this, minSpin, secSpin]() {
            int secs = minSpin->value() * 60 + secSpin->value();
            if (secs < 5) {            // anything shorter is unusable
                secs = 5;
                minSpin->setValue(0);
                secSpin->setValue(5);
            }
            // The preset state is stored too, as the nearest match, so a
            // service that does not know custom times still behaves sensibly.
            writeCfg("display_sleep_timeout",
                     QString::number(TimeoutPill::nearestStateForSeconds(secs)));
            writeCfg("display_sleep_timeout_custom", QString::number(secs));
            m_timeoutPill->setCustomSeconds(secs);
            applyTimeoutSeconds(secs);
            ensureDisplayPowerService();
        });
        return card;
    }

    QWidget *makeLidSwitchCard()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
        QVBoxLayout *v = new QVBoxLayout(card);
        v->setContentsMargins(20, 18, 20, 18);
        v->setSpacing(13);

        QHBoxLayout *top = new QHBoxLayout();
        QLabel *title = new QLabel("Lid Switch", card);
        title->setStyleSheet("font-size:30px; font-weight:bold;");
        top->addWidget(title);
        top->addStretch();
        // Shown only when the helper is missing or alive-but-silent.
        m_lidRestartButton = makeBtn("Restart");
        m_lidRestartButton->setMinimumWidth(160);
        m_lidRestartButton->setVisible(false);
        top->addWidget(m_lidRestartButton);
        m_lidDetectButton = makeBtn("Detect");
        m_lidDetectButton->setMinimumWidth(160);
        top->addWidget(m_lidDetectButton);
        v->addLayout(top);

        QHBoxLayout *choice = new QHBoxLayout();
        QLabel *actionLabel = new QLabel("When lid closes", card);
        actionLabel->setStyleSheet("font-size:22px;");
        choice->addWidget(actionLabel);
        choice->addStretch();
        m_lidActionCombo = makePenCombo(card);
        m_lidActionCombo->addItem("Sleep", "sleep");
        m_lidActionCombo->addItem("Screen Off", "screen_off");
        m_lidActionCombo->addItem("Ignore", "ignore");
        const QString selected = readCfg("display_lid_action", "sleep");
        const int index = m_lidActionCombo->findData(selected);
        m_lidActionCombo->setCurrentIndex(index >= 0 ? index : 0);
        choice->addWidget(m_lidActionCombo);
        v->addLayout(choice);

        m_lidStatusLabel = new QLabel("Checking lid hardware and system power manager…", card);
        m_lidStatusLabel->setStyleSheet("font-size:19px; color:#dedede;");
        m_lidStatusLabel->setWordWrap(true);
        v->addWidget(m_lidStatusLabel);

        connect(m_lidActionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            if (idx < 0) return;
            writeCfg("display_lid_action", m_lidActionCombo->itemData(idx).toString());
            ensureDisplayPowerService();
            QTimer::singleShot(1900, this, [this] { refreshDisplayPowerStatus(); });
        });
        connect(m_lidRestartButton, &QPushButton::clicked, this, [this] {
            m_lidRestartButton->setEnabled(false);
            m_lidStatusLabel->setText("Restarting the display power service…");
            QCoreApplication::processEvents();
            restartDisplayPowerService();
            QTimer::singleShot(700, this, [this] { refreshDisplayPowerStatus(); });
            QTimer::singleShot(2000, this, [this] {
                refreshDisplayPowerStatus();
                if (m_lidRestartButton) m_lidRestartButton->setEnabled(true);
            });
        });
        connect(m_lidDetectButton, &QPushButton::clicked, this, [this] {
            ensureDisplayPowerService();
            const QString helper = displayPowerHelper();
            if (helper.isEmpty()) {
                m_lidStatusLabel->setText("Lid backend not installed. Build and install osm-display-power. "
                                          "No lid action is being managed by this settings page.");
                return;
            }
            m_lidDetectButton->setEnabled(false);
            m_lidStatusLabel->setText("Scanning UPower, ACPI and Linux input switches…");
            QProcess probe;
            probe.start(helper, {"--probe"});
            if (!probe.waitForFinished(2800)) {
                probe.kill();
                probe.waitForFinished(200);
                m_lidStatusLabel->setText("Lid scan timed out; check UPower/elogind services.");
            } else {
                m_lidStatusLabel->setText(QString::fromUtf8(probe.readAllStandardOutput()).trimmed()
                    + "\n" + QString::fromUtf8(probe.readAllStandardError()).trimmed());
            }
            m_lidDetectButton->setEnabled(true);
            QTimer::singleShot(1800, this, [this] { refreshDisplayPowerStatus(); });
        });
        return card;
    }

    QString displayPowerHelper() const
    {
        QString exe = QStandardPaths::findExecutable("osm-display-power");
        if (!exe.isEmpty()) return exe;
        for (const QString &candidate : {
                QCoreApplication::applicationDirPath() + "/osm-display-power",
                QDir::homePath() + "/.local/bin/osm-display-power",
                QString("/usr/local/bin/osm-display-power")}) {
            const QFileInfo f(candidate);
            if (f.exists() && f.isFile() && f.isExecutable()) return candidate;
        }
        return {};
    }

    // Qtile does not necessarily run XDG autostart entries. When the user's
    // normal Qtile config exists, add one managed startup_once hook so the
    // helper is launched in the graphical session on every login.
    bool installQtileStartupHook(const QString &exe)
    {
        const QString configPath = QDir::homePath() + "/.config/qtile/config.py";
        QFileInfo configInfo(configPath);
        if (!configInfo.exists()) return true; // XDG autostart remains available.

        QFile input(configPath);
        if (!input.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
        const QString original = QString::fromUtf8(input.readAll());
        input.close();

        const QString begin = "# BEGIN ALTERNIXOS DISPLAY POWER AUTOSTART";
        const QString end = "# END ALTERNIXOS DISPLAY POWER AUTOSTART";
        QString pythonPath = exe;
        pythonPath.replace("\\", "\\\\");
        pythonPath.replace("'", "\\'");

        const QString block =
            begin + "\n"
            "import subprocess as _alternix_display_power_subprocess\n"
            "from libqtile import hook as _alternix_display_power_hook\n"
            "\n"
            "@_alternix_display_power_hook.subscribe.startup_once\n"
            "def _alternix_display_power_startup():\n"
            "    _alternix_display_power_subprocess.Popen(\n"
            "        ['" + pythonPath + "'],\n"
            "        stdin=_alternix_display_power_subprocess.DEVNULL,\n"
            "        stdout=_alternix_display_power_subprocess.DEVNULL,\n"
            "        stderr=_alternix_display_power_subprocess.DEVNULL,\n"
            "        start_new_session=True,\n"
            "    )\n"
            + end + "\n";

        QString updated = original;
        const int beginPos = updated.indexOf(begin);
        if (beginPos >= 0) {
            const int endPos = updated.indexOf(end, beginPos + begin.size());
            if (endPos < 0) return false;
            const int replaceEnd = endPos + end.size();
            updated.replace(beginPos, replaceEnd - beginPos, block.trimmed());
            if (!updated.endsWith('\n')) updated += '\n';
        } else {
            if (!updated.isEmpty() && !updated.endsWith('\n')) updated += '\n';
            updated += "\n";
            updated += block;
        }
        if (updated == original) return true;

        QSaveFile output(configPath);
        if (!output.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
        output.setPermissions(configInfo.permissions());
        if (output.write(updated.toUtf8()) < 0) {
            output.cancelWriting();
            return false;
        }
        return output.commit();
    }

    static QString displayPowerLogTail()
    {
        QFile file(QDir::homePath() + "/.config/Alternix/osm-display-power.log");
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
        QStringList lines = QString::fromUtf8(file.readAll()).split('\n');
        while (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
        if (lines.size() > 3) lines = lines.mid(lines.size() - 3);
        return lines.join("\n");
    }

    void ensureDisplayPowerService()
    {
        const QString exe = displayPowerHelper();
        if (exe.isEmpty()) {
            if (m_timeoutStatusLabel)
                m_timeoutStatusLabel->setText("X11 timeout applies for this session only. "
                                              "Install osm-display-power for persistence.");
            if (m_lidStatusLabel)
                m_lidStatusLabel->setText("Lid backend not installed; no custom lid behaviour is active.");
            return;
        }
        // Install both XDG autostart and a managed Qtile startup_once hook
        // when the user's Qtile config exists. The helper's per-session lock
        // makes simultaneous launches harmless. Both go through a launcher
        // that clears a stale lock left over from the previous boot.
        const QString launcher = installDisplayPowerLauncher(exe);
        const QString bootExe = launcher.isEmpty() ? exe : launcher;
        const QString autostartDir = QDir::homePath() + "/.config/autostart";
        QDir().mkpath(autostartDir);
        QSaveFile desktop(autostartDir + "/alternix-display-power.desktop");
        if (desktop.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream out(&desktop);
            const QString escaped = QString(bootExe).replace("\\", "\\\\").replace("\"", "\\\"");
            out << "[Desktop Entry]\nType=Application\nName=Alternix Display Power\n"
                << "Comment=Apply screen timeout and laptop lid policy\n"
                << "Exec=\"" << escaped << "\"\n"
                << "Terminal=false\nNoDisplay=true\nX-GNOME-Autostart-enabled=true\n";
            out.flush();
            desktop.commit();
        }
        const bool qtileHookReady = installQtileStartupHook(bootExe);
        if (!qtileHookReady && m_lidStatusLabel) {
            m_lidStatusLabel->setText("Could not update ~/.config/qtile/config.py. "
                                      "The service may not start automatically after reboot.");
        }
        if (!displayPowerServiceRunning()) {
            clearStaleDisplayPowerLock();
            qint64 servicePid = 0;
            const bool launched = QProcess::startDetached(exe, QStringList(),
                                                          QDir::homePath(), &servicePid);
            if (launched) {
                if (m_lidStatusLabel)
                    m_lidStatusLabel->setText("Starting the background display power service…");
            } else if (m_lidStatusLabel) {
                m_lidStatusLabel->setText("Could not launch osm-display-power. Check the helper's "
                                          "installation and permissions.");
            }
        }
        QTimer::singleShot(500, this, [this] { refreshDisplayPowerStatus(); });
        QTimer::singleShot(1900, this, [this] { refreshDisplayPowerStatus(); });
    }

    static QMap<QString, QString> readDisplayPowerStatus()
    {
        QMap<QString, QString> map;
        QFile file(QDir::homePath() + "/.config/Alternix/display-power.status");
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return map;
        while (!file.atEnd()) {
            const QString line = QString::fromUtf8(file.readLine()).trimmed();
            const int eq = line.indexOf('=');
            if (eq > 0) map[line.left(eq)] = line.mid(eq + 1);
        }
        return map;
    }

    // ---- Display power service tracking -------------------------------
    // Two independent sources say whether the helper is alive: the pid it
    // publishes in display-power.status, and the owner recorded in its
    // QLockFile. They can disagree (an older helper build that does not
    // publish a pid, a helper whose status file was lost, or one that is
    // wedged), so both are consulted.
    static bool isDisplayPowerPid(qlonglong pid)
    {
        if (pid < 2) return false;
        const QByteArray cmd = readSmallFile(QString("/proc/%1/cmdline").arg(pid));
        return cmd.contains("osm-display-power");
    }

    static QString displayPowerLockPath()
    {
        return QDir::homePath() + "/.config/Alternix/runtime/alternix-display-power.lock";
    }

    // Pid recorded in the helper's lock file (QLockFile: pid, app, host on
    // separate lines), or 0 when absent or unreadable.
    static qlonglong displayPowerLockPid()
    {
        QFile lf(displayPowerLockPath());
        if (!lf.open(QIODevice::ReadOnly | QIODevice::Text)) return 0;
        bool ok = false;
        const qlonglong pid = QString::fromUtf8(lf.readLine()).trimmed().toLongLong(&ok);
        return ok ? pid : 0;
    }

    // Helper is alive and its status file points at it.
    static bool displayPowerReportingStatus()
    {
        bool ok = false;
        const qlonglong pid = readDisplayPowerStatus().value("pid").toLongLong(&ok);
        return ok && isDisplayPowerPid(pid);
    }

    // Any live helper, whether or not it is reporting status.
    static bool displayPowerServiceRunning()
    {
        return displayPowerReportingStatus() || isDisplayPowerPid(displayPowerLockPid());
    }

    // Every process of ours whose argv[0] is osm-display-power (the 15 char
    // comm limit makes pkill -x unreliable for this name).
    static QList<qlonglong> findDisplayPowerPids()
    {
        QList<qlonglong> pids;
        const qlonglong self = QCoreApplication::applicationPid();
        const QStringList entries = QDir("/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &name : entries) {
            bool ok = false;
            const qlonglong pid = name.toLongLong(&ok);
            if (!ok || pid < 2 || pid == self) continue;
            const QByteArray cmd = readSmallFile(QString("/proc/%1/cmdline").arg(pid));
            const QByteArray argv0 = cmd.left(cmd.indexOf('\0') < 0 ? cmd.size() : cmd.indexOf('\0'));
            if (argv0 == "osm-display-power" || argv0.endsWith("/osm-display-power")) {
                // Only our own processes; kill() on another user's would fail anyway.
                if (QFileInfo(QString("/proc/%1").arg(pid)).ownerId() == getuid())
                    pids << pid;
            }
        }
        return pids;
    }

    // The helper's QLockFile lives in ~/.config, so it survives reboots and
    // crashes. Qt only calls a lock stale when its pid is dead or belongs to a
    // different program it can identify; after a reboot the recorded pid is
    // often reused by a root-owned process whose exe Qt cannot read, so the
    // lock is treated as live and the helper silently skips starting.
    // Remove the lock when its owner is not a live osm-display-power.
    static void clearStaleDisplayPowerLock()
    {
        const QString lockPath = displayPowerLockPath();
        if (!QFileInfo::exists(lockPath)) return;
        if (!isDisplayPowerPid(displayPowerLockPid())) QFile::remove(lockPath);
    }

    // Small launcher used by the boot hooks. It clears a stale lock (see
    // above) and then execs the helper, so the helper starts at login even
    // when the Display page has not been opened. Returns its path, or an
    // empty string if it could not be written.
    static QString installDisplayPowerLauncher(const QString &exe)
    {
        QString quotedExe = exe;
        quotedExe.replace("'", "'\\''");
        const QString script = QString(R"SH(#!/bin/sh
# Generated by Alternix Display settings. Starts osm-display-power at login.
LOCK="$HOME/.config/Alternix/runtime/alternix-display-power.lock"
if [ -f "$LOCK" ]; then
    pid=$(head -n 1 "$LOCK" 2>/dev/null)
    case "$pid" in ''|*[!0-9]*) pid= ;; esac
    if [ -z "$pid" ] || ! tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null | grep -q 'osm-display-power'; then
        rm -f "$LOCK"
    fi
fi
exec '%1' "$@"
)SH").arg(quotedExe);

        const QString path = QDir::homePath() + "/.config/Alternix/osm-display-power-launch.sh";
        QDir().mkpath(QDir::homePath() + "/.config/Alternix");
        if (readSmallFile(path) != script.toUtf8()) {
            QSaveFile f(path);
            if (!f.open(QIODevice::WriteOnly)) return QString();
            f.write(script.toUtf8());
            if (!f.commit()) return QString();
        }
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner | QFileDevice::ReadGroup
                                    | QFileDevice::ExeGroup | QFileDevice::ReadOther
                                    | QFileDevice::ExeOther);
        return path;
    }

    // Stop every running helper (including stale or old-version ones holding
    // the lock), clear a dead lock, then launch a fresh instance.
    bool restartDisplayPowerService()
    {
        const QString exe = displayPowerHelper();
        if (exe.isEmpty()) return false;

        QList<qlonglong> pids = findDisplayPowerPids();
        const qlonglong lockPid = displayPowerLockPid();
        if (isDisplayPowerPid(lockPid) && !pids.contains(lockPid)) pids << lockPid;

        for (qlonglong pid : pids) ::kill(static_cast<pid_t>(pid), SIGTERM);

        // Give them up to ~1.5 s to exit cleanly, then force.
        QElapsedTimer waited;
        waited.start();
        while (waited.elapsed() < 1500) {
            bool anyAlive = false;
            for (qlonglong pid : pids) anyAlive = anyAlive || isDisplayPowerPid(pid);
            if (!anyAlive) break;
            usleep(50 * 1000);
        }
        for (qlonglong pid : pids)
            if (isDisplayPowerPid(pid)) ::kill(static_cast<pid_t>(pid), SIGKILL);
        usleep(100 * 1000);

        // Nothing alive any more, so the lock and status are stale.
        if (!isDisplayPowerPid(displayPowerLockPid())) QFile::remove(displayPowerLockPath());
        QFile::remove(QDir::homePath() + "/.config/Alternix/display-power.status");

        qint64 newPid = 0;
        return QProcess::startDetached(exe, QStringList(), QDir::homePath(), &newPid);
    }

    void refreshDisplayPowerStatus()
    {
        if (!m_lidStatusLabel || !m_timeoutStatusLabel) return;
        if (!displayPowerServiceRunning() || !displayPowerReportingStatus()) {
            if (displayPowerHelper().isEmpty()) return;
            const qlonglong ownerPid = displayPowerLockPid();
            const bool aliveSilent = isDisplayPowerPid(ownerPid);
            QString message = aliveSilent
                ? QString("Display power service is running (pid %1) but is not reporting its status. "
                          "It may be an old version or stuck; press Restart.").arg(ownerPid)
                : "Display power service is not running; automatic lid action unavailable.";
            const QString logTail = displayPowerLogTail();
            if (!logTail.isEmpty()) message += "\n" + logTail;
            else message += "\nDiagnostic log: ~/.config/Alternix/osm-display-power.log";
            m_lidStatusLabel->setText(message);
            m_timeoutStatusLabel->setText(aliveSilent
                ? "Background timeout service is not reporting. Press Restart to recover it."
                : "Background timeout service is not running. Changes only affect this session.");
            if (m_lidRestartButton) m_lidRestartButton->setVisible(true);
            return;
        }
        if (m_lidRestartButton) m_lidRestartButton->setVisible(false);
        const auto st = readDisplayPowerStatus();
        if (st.value("service_state") == "starting") {
            m_lidStatusLabel->setText("Display power service is starting and checking hardware…");
            m_timeoutStatusLabel->setText("The background service has launched; waiting for its first display check.");
            return;
        }
        const QString state = st.value("lid_state", "unknown");
        const bool found = st.value("lid_detected") == "yes";
        QString lidText = found
            ? QString("Lid detected via %1 — %2.").arg(st.value("lid_source"), state)
            : "No readable lid switch found. UPower, ACPI or an accessible Linux input lid switch is required.";
        if (found && st.value("inhibitor") != "active") {
            lidText += "\nWarning: elogind lid override is unavailable; the system may still suspend. "
                       + st.value("inhibitor_error");
        }
        if (found && st.value("lid_action") == "screen_off" && st.value("dpms") != "yes")
            lidText += "\nWarning: X11 DPMS is unavailable; screen-off cannot be guaranteed.";
        if (!st.value("last_action").isEmpty()) lidText += "\n" + st.value("last_action");
        m_lidStatusLabel->setText(lidText);
        m_timeoutStatusLabel->setText(st.value("x11") == "yes"
            ? (st.value("dpms") == "yes"
                ? "Screen blanking and hardware DPMS timeout active; kept applied in the background."
                : "X11 screen blanking active, but hardware DPMS power-off is unavailable.")
            : "Cannot connect to the X11 display. " + st.value("display_error"));
    }

    QWidget *makeAdaptiveRow()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");

        QHBoxLayout *lay = new QHBoxLayout(card);
        lay->setContentsMargins(20, 16, 20, 16);
        lay->setSpacing(20);

        QLabel *lbl = new QLabel("Adaptive Brightness");
        lbl->setStyleSheet("font-size:30px; font-weight:bold;");
        lay->addWidget(lbl);

        lay->addStretch();

        bool on = readCfgBool("display_adaptive_brightness", false);
        m_adaptivePill = new BoolPillToggle(on, card);
        lay->addWidget(m_adaptivePill);

        connect(m_adaptivePill, &QPushButton::clicked, this, [this]() {
            m_adaptivePill->toggle();
            bool state = m_adaptivePill->isOn();
            writeCfg("display_adaptive_brightness", state ? "true" : "false");
            // Placeholder for real adaptive logic
        });

        return card;
    }

    QWidget *makeBootRow()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");

        QHBoxLayout *lay = new QHBoxLayout(card);
        lay->setContentsMargins(20, 16, 20, 16);
        lay->setSpacing(20);

        QLabel *lbl = new QLabel("Boot animation toggle");
        lbl->setStyleSheet("font-size:30px; font-weight:bold;");
        lay->addWidget(lbl);

        lay->addStretch();

        bool on = readCfgBool("display_boot_animation", true);
        m_bootPill = new BoolPillToggle(on, card);
        lay->addWidget(m_bootPill);

        // Apply initial state
        applyBootState(on);

        connect(m_bootPill, &QPushButton::clicked, this, [this]() {
            m_bootPill->toggle();
            bool state = m_bootPill->isOn();
            writeCfg("display_boot_animation", state ? "true" : "false");
            applyBootState(state);
        });

        return card;
    }

    void setRotationError(const QString &message)
    {
        if (!m_sensorHintLabel) return;
        m_sensorHintLabel->setText(message);
        m_sensorHintLabel->setVisible(!message.isEmpty());
    }

    QWidget *makeAutoRotateRow()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");

        QHBoxLayout *lay = new QHBoxLayout(card);
        lay->setContentsMargins(20, 16, 20, 16);
        lay->setSpacing(20);

        QLabel *lbl = new QLabel("Auto-Rotate");
        lbl->setStyleSheet("font-size:30px; font-weight:bold;");
        lay->addWidget(lbl);
        lay->addStretch();

        // Show the actual running state even if the configuration is stale.
        m_autoRotatePill = new BoolPillToggle(rotateMonitorRunning(), card);
        lay->addWidget(m_autoRotatePill);

        connect(m_autoRotatePill, &QPushButton::clicked, this, [this]() {
            const bool desired = !m_autoRotatePill->isOn();
            const QString script = rotateScriptDir() + "/alternix-rotate-toggle.sh";
            if (!QFileInfo::exists(script)) {
                setRotationError("Auto-Rotate script missing: " + script);
                return;
            }

            // The controller starts the monitor detached itself. Wait for its
            // short command to exit so missing commands and permissions errors
            // are actually reported to the user.
            QProcess controller;
            controller.start("bash", {script, desired ? "on" : "off"});
            if (!controller.waitForFinished(4500) || controller.exitCode() != 0) {
                if (controller.state() != QProcess::NotRunning) controller.kill();
                const QString detail = QString::fromUtf8(controller.readAllStandardError()).trimmed();
                setRotationError(detail.isEmpty() ? "Auto-Rotate controller did not start successfully" : detail);
                return;
            }

            if (!desired) {
                m_autoRotatePill->setState(false);
                writeCfg("display_auto_rotate", "false");
                setRotationError(QString());
                refreshSensorInfo();
                return;
            }

            m_autoRotatePill->setEnabled(false);
            QTimer *check = new QTimer(this);
            check->setInterval(1000);
            int *attempts = new int(0);
            connect(check, &QTimer::timeout, this, [this, check, attempts]() {
                ++(*attempts);
                const bool ready = rotateMonitorRunning();
                if (ready || *attempts >= 18) {
                    check->stop();
                    check->deleteLater();
                    delete attempts;
                    m_autoRotatePill->setEnabled(true);
                    m_autoRotatePill->setState(ready);
                    writeCfg("display_auto_rotate", ready ? "true" : "false");
                    if (!ready) {
                        setRotationError("Sensor monitor has not reported a usable orientation. "
                                         "Check ~/.config/Alternix/logs/rotate-monitor.log "
                                         "and use Scan / Admin Setup below.");
                    } else {
                        setRotationError(QString());
                    }
                    refreshSensorInfo();
                }
            });
            check->start();
        });

        return card;
    }

    QWidget *makeRotationSensorCard()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");

        QVBoxLayout *v = new QVBoxLayout(card);
        v->setContentsMargins(20, 16, 20, 16);
        v->setSpacing(10);

        QHBoxLayout *hdrRow = new QHBoxLayout();
        QLabel *header = new QLabel("Rotation Sensor");
        header->setStyleSheet("font-size:26px; font-weight:bold;");
        hdrRow->addWidget(header);
        hdrRow->addStretch();

        m_scanBtn = makeBtn("Scan", "white");
        m_scanBtn->setMinimumSize(140, 54);
        hdrRow->addWidget(m_scanBtn);
        m_adminSetupBtn = makeBtn("Admin Setup", "white");
        m_adminSetupBtn->setMinimumSize(160, 54);
        hdrRow->addWidget(m_adminSetupBtn);
        v->addLayout(hdrRow);

        auto addRow = [&](const QString &name, QLabel *&valueLabel) {
            QHBoxLayout *h = new QHBoxLayout();
            h->setContentsMargins(0, 0, 0, 0);
            h->setSpacing(6);
            QLabel *l = new QLabel(name);
            valueLabel = new QLabel("Not scanned yet");
            valueLabel->setStyleSheet("color:#e0e0e0;");
            valueLabel->setWordWrap(true);
            h->addWidget(l);
            h->addStretch();
            h->addWidget(valueLabel, 1);
            v->addLayout(h);
        };

        addRow("Sensor detected", m_sensorFoundLabel);
        addRow("Sensor name",     m_sensorNameLabel);
        addRow("Driver / module", m_sensorDriverLabel);
        addRow("iio-sensor-proxy", m_sensorProxyLabel);
        addRow("Accelerometer available", m_sensorCapabilityLabel);
        addRow("Orientation",     m_sensorOrientLabel);

        // Invert direction — some accelerometers are mounted the other
        // way round on this exact panel, so left/right can come out
        // swapped. Flip this instead of touching the script.
        QHBoxLayout *invRow = new QHBoxLayout();
        QLabel *invLbl = new QLabel("Invert rotation direction");
        invRow->addWidget(invLbl);
        invRow->addStretch();

        bool inverted = QFile::exists(rotateInvertPath())
            && QString::fromUtf8(readSmallFile(rotateInvertPath())).trimmed() == "yes";
        m_invertPill = new BoolPillToggle(inverted, card);
        invRow->addWidget(m_invertPill);
        v->addLayout(invRow);

        connect(m_invertPill, &QPushButton::clicked, this, [this]() {
            m_invertPill->toggle();
            writeSmallFile(rotateInvertPath(), m_invertPill->isOn() ? "yes" : "no");
            QProcess::startDetached("bash", {rotateScriptDir() + "/alternix-rotate-toggle.sh", "refresh"});
        });

        // Only shown when the scan didn't find/start something — carries
        // the REASON + HINT the detector script worked out (dmesg-based
        // diagnosis, log file paths, etc) instead of leaving a bare "no".
        m_sensorHintLabel = new QLabel("");
        m_sensorHintLabel->setWordWrap(true);
        m_sensorHintLabel->setStyleSheet("color:#ffb454; font-size:20px;");
        m_sensorHintLabel->setVisible(false);
        v->addWidget(m_sensorHintLabel);

        const auto scan = [this](bool admin) {
            static bool scanning = false;
            if (scanning) return;
            scanning = true;
            m_scanBtn->setEnabled(false);
            m_adminSetupBtn->setEnabled(false);
            QPushButton *active = admin ? m_adminSetupBtn : m_scanBtn;
            const QString caption = admin ? "Admin Setup" : "Scan";
            QMap<QString, QString> r = runRotateScan(admin, [active](int frame) {
                active->setText(QString::fromUtf8(ROTATE_SPIN_FRAMES[frame]) + "  Working…");
            });
            applyScanResult(r);
            active->setText(caption);
            m_scanBtn->setEnabled(true);
            m_adminSetupBtn->setEnabled(true);
            scanning = false;
        };
        connect(m_scanBtn, &QPushButton::clicked, this, [scan]() { scan(false); });
        connect(m_adminSetupBtn, &QPushButton::clicked, this, [scan]() { scan(true); });

        // Do an initial silent status read (no driver poking) so the
        // page isn't blank on first open.
        QTimer::singleShot(0, this, [this]() { refreshSensorInfo(); });

        return card;
    }

    // ------------- touch / stylus settings -----------------
    static QString readPenSetting(const QString &key, const QString &def = QString())
    {
        QFile file(QDir::homePath() + "/.config/Alternix/stylus.conf");
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return def;
        const QByteArray prefix = (key + "=").toUtf8();
        while (!file.atEnd()) {
            const QByteArray line = file.readLine().trimmed();
            if (line.startsWith(prefix))
                return QString::fromUtf8(line.mid(prefix.size()));
        }
        return def;
    }

    static QComboBox *makePenCombo(QWidget *parent)
    {
        QComboBox *combo = new QComboBox(parent);
        combo->setMinimumHeight(54);
        combo->setMinimumWidth(120);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setStyleSheet(
            "QComboBox { background:#555555; color:white; border:1px solid #777777; "
            "border-radius:16px; padding:5px 16px; font-size:21px; }"
            "QComboBox::drop-down { border:0px; width:40px; }"
            "QComboBox QAbstractItemView { background:#444444; color:white; "
            "selection-background-color:#33aaff; font-size:21px; }");
        return combo;
    }

    QWidget *makeTouchPenCard()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
        QVBoxLayout *v = new QVBoxLayout(card);
        v->setContentsMargins(20, 18, 20, 18);
        v->setSpacing(14);

        QHBoxLayout *header = new QHBoxLayout();
        QLabel *title = new QLabel("Touchscreen & Stylus");
        title->setStyleSheet("font-size:28px; font-weight:bold;");
        header->addWidget(title);
        header->addStretch();
        m_penScanBtn = makeBtn("Detect", "white");
        m_penScanBtn->setMinimumWidth(175);
        header->addWidget(m_penScanBtn);
        v->addLayout(header);

        QLabel *hint = new QLabel(
            "Barrel button 1 = lower button (nearest the pen tip); "
            "barrel button 2 = upper button (nearest the end cap). "
            "Wacom AES pens may expose the lower button as a separate eraser tool. "
            "The third button on the end cap is a separate Bluetooth shortcut, "
            "not an X11 barrel button. Settings apply to the current user.");
        hint->setWordWrap(true);
        hint->setStyleSheet("color:#dddddd; font-size:19px;");
        v->addWidget(hint);

        m_penHardwareLabel = new QLabel("Detecting touchscreen and pen devices…");
        m_penHardwareLabel->setWordWrap(true);
        m_penHardwareLabel->setStyleSheet("font-size:20px; color:#e0e0e0;");
        v->addWidget(m_penHardwareLabel);

        const auto addCombo = [card, v](const QString &caption, QComboBox *&combo) {
            QWidget *row = new QWidget(card);
            row->setMinimumWidth(0);
            row->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            row->setStyleSheet("background:transparent;");
            QHBoxLayout *h = new QHBoxLayout(row);
            h->setContentsMargins(0, 6, 0, 6);
            QLabel *label = new QLabel(caption, row);
            label->setMinimumWidth(0);
            label->setWordWrap(true);
            label->setStyleSheet("font-size:21px;");
            h->addWidget(label);
            combo = makePenCombo(row);
            h->addWidget(combo, 1);
            v->addWidget(row);
        };
        addCombo("Stylus", m_penCombo);
        m_penCombo->addItem("All detected pens", QString());

        addCombo("Pressure response", m_penPressureCombo);
        m_penPressureCombo->addItem("Soft (lighter touch)", "soft");
        m_penPressureCombo->addItem("Normal", "normal");
        m_penPressureCombo->addItem("Firm (more pressure)", "firm");

        addCombo("Barrel button 1 (lower)", m_penButton1Combo);
        addCombo("Barrel button 2 (upper)", m_penButton2Combo);
        for (QComboBox *combo : {m_penButton1Combo, m_penButton2Combo}) {
            combo->addItem("Right click", "right");
            combo->addItem("Middle click", "middle");
            combo->addItem("Left click", "left");
            combo->addItem("Back", "back");
            combo->addItem("Forward", "forward");
            combo->addItem("Disabled", "disabled");
        }
        addCombo("Map to display", m_penOutputCombo);
        m_penOutputCombo->addItem("Built-in / automatic", "auto");

        QWidget *touchRow = new QWidget(card);
        touchRow->setMinimumWidth(0);
        touchRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        touchRow->setStyleSheet("background:transparent;");
        QHBoxLayout *touchLay = new QHBoxLayout(touchRow);
        touchLay->setContentsMargins(0, 4, 0, 4);
        QLabel *touchLabel = new QLabel("Touchscreen enabled");
        touchLabel->setStyleSheet("font-size:21px;");
        touchLay->addWidget(touchLabel);
        touchLay->addStretch();
        m_touchEnabledPill = new BoolPillToggle(readPenSetting("TOUCH_ENABLED", "yes") != "no", card);
        touchLay->addWidget(m_touchEnabledPill);
        v->addWidget(touchRow);
        connect(m_touchEnabledPill, &QPushButton::clicked, this, [this]() {
            m_touchEnabledPill->toggle();
        });

        const auto selectValue = [](QComboBox *combo, const QString &value) {
            const int index = combo->findData(value);
            if (index >= 0) combo->setCurrentIndex(index);
        };
        selectValue(m_penPressureCombo, readPenSetting("PRESSURE", "normal"));
        selectValue(m_penButton1Combo, readPenSetting("BUTTON_1", "right"));
        selectValue(m_penButton2Combo, readPenSetting("BUTTON_2", "middle"));

        m_penApplyBtn = makeBtn("Apply & Save", "white");
        m_penApplyBtn->setStyleSheet(altBtnBright());
        v->addWidget(m_penApplyBtn, 0, Qt::AlignRight);

        m_penStatusLabel = new QLabel;
        m_penStatusLabel->setWordWrap(true);
        m_penStatusLabel->setStyleSheet("font-size:19px; color:#ffcf80;");
        v->addWidget(m_penStatusLabel);

        connect(m_penScanBtn, &QPushButton::clicked, this, [this]() { scanPenHardware(); });
        connect(m_penApplyBtn, &QPushButton::clicked, this, [this]() { applyPenSettings(); });
        QTimer::singleShot(0, this, [this]() { scanPenHardware(); });
        return card;
    }

    void scanPenHardware()
    {
        const QString backend = rotateScriptDir() + "/alternix-stylus-apply.sh";
        if (!QFileInfo::exists(backend)) {
            m_penHardwareLabel->setText("Pen backend missing: " + backend);
            return;
        }
        m_penScanBtn->setEnabled(false);
        QProcess scan;
        scan.start("bash", {backend, "scan"});
        if (!scan.waitForFinished(6500) || scan.exitStatus() != QProcess::NormalExit || scan.exitCode() != 0) {
            if (scan.state() != QProcess::NotRunning) scan.kill();
            const QString out = QString::fromUtf8(scan.readAllStandardOutput()).trimmed();
            const QString err = QString::fromUtf8(scan.readAllStandardError()).trimmed();
            m_penHardwareLabel->setText("Detection unavailable: " + (out.isEmpty() ? err : out));
            m_penScanBtn->setEnabled(true);
            return;
        }

        QString savedPen = m_penCombo->currentData().toString();
        QString savedOutput = m_penOutputCombo->currentData().toString();
        if (m_penCombo->count() <= 1) savedPen = readPenSetting("PEN_NAME");
        if (m_penOutputCombo->count() <= 1) savedOutput = readPenSetting("OUTPUT", "auto");
        m_penCombo->clear();
        m_penCombo->addItem("All detected pens", QString());
        m_penOutputCombo->clear();
        m_penOutputCombo->addItem("Built-in / automatic", "auto");
        QStringList penNames, touchNames;
        int wacomCount = 0;
        int aesCount = 0;
        for (const QString &line : QString::fromUtf8(scan.readAllStandardOutput()).split('\n')) {
            const QStringList fields = line.trimmed().split('\t');
            if (fields.size() < 2) continue;
            if (fields.at(0) == "PEN" && fields.size() >= 4) {
                const QString name = fields.at(2);
                // Eraser tool entries have their own XInput endpoints; avoid
                // applying the tip button layout to a separate eraser.
                if (name.contains("eraser", Qt::CaseInsensitive)) continue;
                if (!penNames.contains(name)) {
                    penNames.append(name);
                    m_penCombo->addItem(name + (fields.at(3) == "wacom" ? " (Wacom)" : " (libinput)"), name);
                }
                if (fields.at(3) == "wacom") ++wacomCount;
            } else if (fields.at(0) == "TOUCH" && fields.size() >= 4) {
                touchNames.append(fields.at(2));
            } else if (fields.at(0) == "LAYOUT" && fields.size() >= 3) {
                if (fields.at(2) == "aes-eraser") ++aesCount;
            } else if (fields.at(0) == "OUTPUT") {
                m_penOutputCombo->addItem(fields.at(1), fields.at(1));
            }
        }
        const int penIndex = m_penCombo->findData(savedPen);
        if (penIndex >= 0) m_penCombo->setCurrentIndex(penIndex);
        const int outIndex = m_penOutputCombo->findData(savedOutput);
        if (outIndex >= 0) m_penOutputCombo->setCurrentIndex(outIndex);
        m_penHardwareLabel->setText(QString("Detected %1 pen device(s), %2 touchscreen(s). %3 %4")
            .arg(penNames.size()).arg(touchNames.size())
            .arg(wacomCount ? "Wacom X11 controls available." :
                 "libinput controls will be used where supported.")
            .arg(aesCount ? QString("%1 pen(s) have a separate lower-barrel eraser switch.").arg(aesCount)
                          : QString()));
        m_penStatusLabel->setText(penNames.isEmpty()
            ? "No compatible stylus currently detected. Touch may still work; check the kernel HID/Wacom device if a pen is expected."
            : QString());
        m_penScanBtn->setEnabled(true);
    }

    void applyPenSettings()
    {
        const QString backend = rotateScriptDir() + "/alternix-stylus-apply.sh";
        if (!QFileInfo::exists(backend)) {
            m_penStatusLabel->setText("Pen backend missing: " + backend);
            return;
        }
        m_penApplyBtn->setEnabled(false);
        QProcess apply;
        apply.start("bash", {
            backend, "save", m_penCombo->currentData().toString(),
            m_penPressureCombo->currentData().toString(),
            m_penButton1Combo->currentData().toString(),
            m_penButton2Combo->currentData().toString(),
            m_touchEnabledPill->isOn() ? "yes" : "no",
            m_penOutputCombo->currentData().toString()
        });
        if (!apply.waitForFinished(8000) || apply.exitStatus() != QProcess::NormalExit || apply.exitCode() != 0) {
            if (apply.state() != QProcess::NotRunning) apply.kill();
            const QString error = QString::fromUtf8(apply.readAllStandardError()).trimmed();
            const QString out = QString::fromUtf8(apply.readAllStandardOutput()).trimmed();
            m_penStatusLabel->setText("Could not apply settings: " + (error.isEmpty() ? out : error));
        } else {
            QStringList warnings, details;
            for (const QString &line : QString::fromUtf8(apply.readAllStandardOutput()).split('\n')) {
                if (line.startsWith("WARNING=")) warnings << line.mid(8);
                else if (line.startsWith("INFO=")) details << line.mid(5);
            }
            QString status = warnings.isEmpty() ? "Pen and touch settings saved and applied."
                                                : "Settings saved with device limitations:\n" + warnings.join("\n");
            if (!details.isEmpty()) status += "\n" + details.join("\n");
            m_penStatusLabel->setText(status);
        }
        m_penApplyBtn->setEnabled(true);
    }

    // ------------- multi-monitor settings -----------------
    QWidget *makeMonitorSettingsCard()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
        QVBoxLayout *v = new QVBoxLayout(card);
        v->setContentsMargins(20, 18, 20, 18);
        v->setSpacing(12);

        QHBoxLayout *header = new QHBoxLayout;
        QLabel *title = new QLabel("Multiple Monitors", card);
        title->setStyleSheet("font-size:28px; font-weight:bold;");
        header->addWidget(title);
        header->addStretch();
        m_monitorRefreshButton = makeBtn("Refresh", "white");
        m_monitorRefreshButton->setMinimumWidth(155);
        header->addWidget(m_monitorRefreshButton);
        v->addLayout(header);

        QLabel *hint = new QLabel(
            "Configure connected X11 displays. Choose a resolution and position for each "
            "monitor, then Apply. Keep at least one display enabled and select one primary display.", card);
        hint->setWordWrap(true);
        hint->setStyleSheet("font-size:18px; color:#dddddd;");
        v->addWidget(hint);

        m_monitorRows = new QWidget(card);
        m_monitorRows->setMinimumWidth(0);
        m_monitorRows->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        m_monitorRows->setStyleSheet("background:transparent;");
        m_monitorRowsLayout = new QVBoxLayout(m_monitorRows);
        m_monitorRowsLayout->setContentsMargins(0, 0, 0, 0);
        m_monitorRowsLayout->setSpacing(9);
        v->addWidget(m_monitorRows);

        m_monitorStatusLabel = new QLabel("Detecting connected displays…", card);
        m_monitorStatusLabel->setWordWrap(true);
        m_monitorStatusLabel->setStyleSheet("font-size:18px; color:#dedede;");
        v->addWidget(m_monitorStatusLabel);
        m_monitorApplyButton = makeBtn("Apply Display Layout", "white");
        m_monitorApplyButton->setStyleSheet(altBtnBright());
        v->addWidget(m_monitorApplyButton, 0, Qt::AlignRight);

        connect(m_monitorRefreshButton, &QPushButton::clicked, this,
                [this] { refreshMonitorControls(); });
        connect(m_monitorApplyButton, &QPushButton::clicked, this,
                [this] { applyMonitorLayout(); });
        QTimer::singleShot(0, this, [this] { refreshMonitorControls(); });
        return card;
    }

    void clearMonitorRows()
    {
        m_monitorControls.clear();
        while (m_monitorRowsLayout && m_monitorRowsLayout->count()) {
            QLayoutItem *item = m_monitorRowsLayout->takeAt(0);
            if (item->widget()) item->widget()->deleteLater();
            delete item;
        }
    }

    void refreshMonitorControls()
    {
        if (!m_monitorRowsLayout || !m_monitorStatusLabel) return;
        clearMonitorRows();
        const QString xrandr = QStandardPaths::findExecutable("xrandr");
        if (xrandr.isEmpty()) {
            m_monitorStatusLabel->setText("XRandR is unavailable. Install x11-xserver-utils and run this app inside the Qtile X11 session.");
            m_monitorApplyButton->setEnabled(false);
            return;
        }

        QProcess query;
        query.start(xrandr, {"--query"});
        if (!query.waitForFinished(3000) || query.exitStatus() != QProcess::NormalExit || query.exitCode() != 0) {
            if (query.state() != QProcess::NotRunning) query.kill();
            const QString error = QString::fromUtf8(query.readAllStandardError()).trimmed();
            m_monitorStatusLabel->setText("Could not query XRandR. Check DISPLAY/XAUTHORITY. " + error);
            m_monitorApplyButton->setEnabled(false);
            return;
        }

        const QStringList lines = QString::fromUtf8(query.readAllStandardOutput()).split('\n');
        const QRegularExpression outputRe("^([^\\s]+)\\s+(connected|disconnected)(?:\\s+(primary))?(?:\\s+(\\d+x\\d+)([+-]\\d+[+-]\\d+))?");
        const QRegularExpression modeRe("^\\s+(\\d+x\\d+)\\s+(.+)$");
        QString currentOutput;
        int connected = 0;

        for (const QString &line : lines) {
            const auto outputMatch = outputRe.match(line);
            if (outputMatch.hasMatch()) {
                currentOutput.clear();
                if (outputMatch.captured(2) != "connected") continue;
                currentOutput = outputMatch.captured(1);
                ++connected;

                QFrame *row = new QFrame(m_monitorRows);
                row->setMinimumWidth(0);
                row->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                row->setStyleSheet("QFrame { background:#555555; border-radius:16px; }");
                QVBoxLayout *rowLayout = new QVBoxLayout(row);
                rowLayout->setContentsMargins(16, 12, 16, 12);
                rowLayout->setSpacing(7);
                QHBoxLayout *top = new QHBoxLayout;
                QLabel *name = new QLabel(currentOutput, row);
                name->setStyleSheet("font-size:22px; font-weight:bold;");
                top->addWidget(name);
                top->addStretch();
                QCheckBox *enabled = new QCheckBox("Enabled", row);
                enabled->setChecked(true);
                enabled->setStyleSheet("font-size:18px;");
                top->addWidget(enabled);
                QCheckBox *primary = new QCheckBox("Primary", row);
                primary->setChecked(outputMatch.captured(3) == "primary");
                primary->setStyleSheet("font-size:18px;");
                top->addWidget(primary);
                rowLayout->addLayout(top);

                QHBoxLayout *settings = new QHBoxLayout;
                QComboBox *resolution = makePenCombo(row);
                resolution->setMinimumWidth(120);
                QComboBox *position = makePenCombo(row);
                position->addItem("Right of primary", "right");
                position->addItem("Left of primary", "left");
                position->addItem("Above primary", "above");
                position->addItem("Below primary", "below");
                position->addItem("Mirror primary", "same");
                QLabel *resolutionLabel = new QLabel("Resolution", row);
                resolutionLabel->setWordWrap(true);
                QLabel *positionLabel = new QLabel("Position", row);
                positionLabel->setWordWrap(true);
                settings->addWidget(resolutionLabel);
                settings->addWidget(resolution, 1);
                settings->addWidget(positionLabel);
                settings->addWidget(position, 1);
                rowLayout->addLayout(settings);
                m_monitorRowsLayout->addWidget(row);

                MonitorControls controls;
                controls.name = currentOutput;
                controls.enabled = enabled;
                controls.primary = primary;
                controls.resolution = resolution;
                controls.position = position;
                m_monitorControls.append(controls);

                connect(enabled, &QCheckBox::toggled, this, [resolution, position, primary](bool on) {
                    resolution->setEnabled(on);
                    position->setEnabled(on && !primary->isChecked());
                    primary->setEnabled(on);
                });
                connect(primary, &QCheckBox::toggled, this, [this, primary](bool checked) {
                    if (checked) {
                        for (const MonitorControls &other : m_monitorControls)
                            if (other.primary && other.primary != primary) other.primary->setChecked(false);
                    }
                    for (const MonitorControls &item : m_monitorControls)
                        if (item.primary == primary && item.position)
                            item.position->setEnabled(item.enabled->isChecked() && !checked);
                });
                continue;
            }

            if (currentOutput.isEmpty()) continue;
            const auto modeMatch = modeRe.match(line);
            if (!modeMatch.hasMatch()) continue;
            const QString modeName = modeMatch.captured(1);
            for (MonitorControls &item : m_monitorControls) {
                if (item.name == currentOutput && item.resolution->findData(modeName) < 0)
                    item.resolution->addItem(modeName, modeName);
            }
        }

        for (MonitorControls &item : m_monitorControls) {
            const QRegularExpression activeRe("^" + QRegularExpression::escape(item.name)
                + "\\s+connected(?:\\s+primary)?\\s+(\\d+x\\d+)");
            for (const QString &line : lines) {
                const auto match = activeRe.match(line);
                if (match.hasMatch()) {
                    const int index = item.resolution->findData(match.captured(1));
                    if (index >= 0) item.resolution->setCurrentIndex(index);
                    break;
                }
            }
            if (item.primary->isChecked()) item.position->setEnabled(false);
        }
        if (connected == 0) {
            QLabel *none = new QLabel("No connected XRandR outputs detected.", m_monitorRows);
            none->setStyleSheet("font-size:20px; color:#dddddd;");
            m_monitorRowsLayout->addWidget(none);
        }
        m_monitorApplyButton->setEnabled(connected > 0);
        m_monitorStatusLabel->setText(QString("Detected %1 connected display(s). Changes apply to the current X11 session.").arg(connected));
    }

    void applyMonitorLayout()
    {
        if (m_monitorControls.isEmpty()) return;
        const QString xrandr = QStandardPaths::findExecutable("xrandr");
        if (xrandr.isEmpty()) return;
        QList<MonitorControls*> active;
        MonitorControls *primary = nullptr;
        for (MonitorControls &item : m_monitorControls) {
            if (!item.enabled->isChecked()) continue;
            active.append(&item);
            if (item.primary->isChecked()) primary = &item;
        }
        if (active.isEmpty()) {
            QMessageBox::warning(this, "Display layout", "At least one monitor must remain enabled.");
            return;
        }
        if (!primary) {
            primary = active.first();
            primary->primary->setChecked(true);
        }
        for (MonitorControls *item : active)
            if (item != primary) item->primary->setChecked(false);

        QStringList args;
        for (const MonitorControls &item : m_monitorControls)
            if (!item.enabled->isChecked()) args << "--output" << item.name << "--off";
        args << "--output" << primary->name
             << "--mode" << primary->resolution->currentData().toString()
             << "--primary" << "--pos" << "0x0";
        for (MonitorControls *item : active) {
            if (item == primary) continue;
            args << "--output" << item->name << "--mode" << item->resolution->currentData().toString();
            const QString relation = item->position->currentData().toString();
            if (relation == "left") args << "--left-of" << primary->name;
            else if (relation == "above") args << "--above" << primary->name;
            else if (relation == "below") args << "--below" << primary->name;
            else if (relation == "same") args << "--same-as" << primary->name;
            else args << "--right-of" << primary->name;
        }

        m_monitorApplyButton->setEnabled(false);
        QProcess apply;
        apply.start(xrandr, args);
        const bool finished = apply.waitForFinished(7000);
        const QString error = QString::fromUtf8(apply.readAllStandardError()).trimmed();
        if (!finished || apply.exitStatus() != QProcess::NormalExit || apply.exitCode() != 0) {
            if (apply.state() != QProcess::NotRunning) { apply.kill(); apply.waitForFinished(250); }
            m_monitorStatusLabel->setText("Could not apply display layout. " + error);
            QMessageBox::warning(this, "Display layout", m_monitorStatusLabel->text());
        } else {
            m_monitorStatusLabel->setText("Display layout applied successfully.");
            QTimer::singleShot(500, this, [this] { refreshMonitorControls(); });
        }
        m_monitorApplyButton->setEnabled(true);
    }

    QWidget *makeScreenInfoCard()
    {
        QFrame *card = new QFrame;
        card->setMinimumWidth(0);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        card->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");

        QVBoxLayout *v = new QVBoxLayout(card);
        v->setContentsMargins(20, 16, 20, 16);
        v->setSpacing(10);

        QLabel *header = new QLabel("Screen Info");
        header->setStyleSheet("font-size:26px; font-weight:bold;");
        v->addWidget(header);

        QList<QScreen*> screens = QGuiApplication::screens();
        if (screens.isEmpty()) {
            QLabel *none = new QLabel("No screens detected");
            none->setStyleSheet("font-size:22px;");
            v->addWidget(none);
        } else {
            for (int i = 0; i < screens.size(); ++i) {
                v->addWidget(makeScreenMiniCard(screens[i], i));
            }
        }

        return card;
    }

    QWidget *makeScreenMiniCard(QScreen *s, int idx)
    {
        QFrame *mini = new QFrame;
        mini->setMinimumWidth(0);
        mini->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        mini->setStyleSheet("QFrame { background:#555555; border-radius:18px; }");

        QVBoxLayout *v = new QVBoxLayout(mini);
        v->setContentsMargins(20, 12, 20, 12);
        v->setSpacing(4);

        QLabel *hdr = new QLabel(QString("Screen %1: %2").arg(idx).arg(s->name()));
        hdr->setStyleSheet("font-size:24px; font-weight:bold;");
        v->addWidget(hdr);

        auto addRow = [&](const QString &name, const QString &val) {
            QHBoxLayout *h = new QHBoxLayout();
            h->setContentsMargins(0,0,0,0);
            h->setSpacing(6);
            QLabel *l = new QLabel(name);
            QLabel *r = new QLabel(val);
            r->setStyleSheet("color:#e0e0e0;");
            h->addWidget(l);
            h->addStretch();
            h->addWidget(r);
            v->addLayout(h);
        };

        addRow("Resolution",
               QString("%1 x %2").arg(s->size().width()).arg(s->size().height()));
        addRow("Refresh",
               QString("%1 Hz").arg((int)s->refreshRate()));
        addRow("DPI",
               QString::number((int)s->logicalDotsPerInch()));
        addRow("Physical",
               QString("%1mm x %2mm")
               .arg(s->physicalSize().width())
               .arg(s->physicalSize().height()));

        return mini;
    }

    // ------------- backends ---------------------------
    void applyTimeoutState(int st)
    {
        applyTimeoutSeconds(TimeoutPill::secondsForState(st));
    }

    void applyTimeoutSeconds(int secs)
    {
        const QString xset = QStandardPaths::findExecutable("xset");
        if (xset.isEmpty()) {
            if (m_timeoutStatusLabel)
                m_timeoutStatusLabel->setText("xset is not installed; screen timeout cannot be applied.");
            return;
        }
        const auto invoke = [&xset](const QStringList &args) {
            QProcess p;
            p.start(xset, args);
            if (!p.waitForFinished(1700)) {
                p.kill();
                p.waitForFinished(200);
                return false;
            }
            return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
        };
        const bool blankOK = secs == 0
            ? invoke({"s", "off"})
            : invoke({"s", QString::number(secs), "60"});
        const QString seconds = QString::number(secs);
        const bool dpmsOK = (secs == 0 || invoke({"+dpms"}))
                            && invoke({"dpms", seconds, seconds, seconds});
        if (m_timeoutStatusLabel) {
            m_timeoutStatusLabel->setText(!blankOK
                ? "Could not set X11 screen timeout. Check DISPLAY/XAUTHORITY and xset."
                : (dpmsOK ? "Screen timeout applied; background service will maintain it."
                          : "Screen blanking applied; DPMS is unsupported or unavailable."));
        }
    }

    void applyBootState(bool on)
    {
        if (on)
            system("alternix-toggle-bootanimation on");
        else
            system("alternix-toggle-bootanimation off");
    }

    // Lightweight, read-only status check — does NOT load kernel modules
    // or start iio-sensor-proxy. That's what the "Scan / Setup" button
    // (runRotateScan, which runs alternix-rotate-setup.sh) is for. This
    // just refreshes what's currently running so the page isn't blank.
    void refreshSensorInfo()
    {
        const RotateSensorInfo sensor = readRotateSensorInfo();
        if (m_sensorFoundLabel) {
            if (sensor.found) m_sensorFoundLabel->setText("Yes");
            else if (m_sensorFoundLabel->text() == "Not scanned yet")
                m_sensorFoundLabel->setText("Not detected yet (use Scan / Setup)");
        }
        if (sensor.found) {
            if (m_sensorNameLabel) m_sensorNameLabel->setText(sensor.name);
            if (m_sensorDriverLabel)
                m_sensorDriverLabel->setText(sensor.driver.isEmpty() ? "—" : sensor.driver);
        }

        bool sensorProxyOnBus = false;
        if (m_sensorOrientLabel || m_sensorProxyLabel) {
            QProcess p;
            p.start("dbus-send", {
                "--system", "--print-reply", "--dest=net.hadess.SensorProxy",
                "/net/hadess/SensorProxy", "org.freedesktop.DBus.Properties.Get",
                "string:net.hadess.SensorProxy", "string:AccelerometerOrientation"
            });
            if (!p.waitForFinished(1200)) {
                p.kill();
                p.waitForFinished(200);
            }
            const QString out = QString::fromUtf8(p.readAllStandardOutput());
            const QRegularExpression re("variant\\s+string\\s+\"([^\"]+)\"");
            const QRegularExpressionMatch match = re.match(out);
            sensorProxyOnBus = p.exitStatus() == QProcess::NormalExit
                               && p.exitCode() == 0;
            if (m_sensorOrientLabel)
                m_sensorOrientLabel->setText(match.hasMatch() ? match.captured(1) : "Unknown");
        }
        if (m_sensorProxyLabel) {
            m_sensorProxyLabel->setText(sensorProxyOnBus || rotationProxyRunning()
                ? "Running" : "Not running (use Admin Setup)");
        }
        if (m_sensorCapabilityLabel) {
            QProcess cap;
            cap.start("dbus-send", {
                "--system", "--print-reply", "--reply-timeout=1000",
                "--dest=net.hadess.SensorProxy", "/net/hadess/SensorProxy",
                "org.freedesktop.DBus.Properties.Get",
                "string:net.hadess.SensorProxy", "string:HasAccelerometer"
            });
            if (!cap.waitForFinished(1400)) { cap.kill(); cap.waitForFinished(150); }
            const QString resp = QString::fromUtf8(cap.readAllStandardOutput());
            m_sensorCapabilityLabel->setText(resp.contains("boolean true") ? "Yes" :
                (resp.contains("boolean false") ? "No" : "Unknown"));
        }
        if (m_autoRotatePill && m_autoRotatePill->isEnabled())
            m_autoRotatePill->setState(rotateMonitorRunning());
    }

    // Applies the full output of alternix-rotate-setup.sh (driver load +
    // sysfs scan + iio-sensor-proxy start) to the info labels.
    void applyScanResult(const QMap<QString, QString> &r)
    {
        if (m_sensorFoundLabel) {
            if (!r.contains("SENSOR_FOUND"))
                m_sensorFoundLabel->setText("Setup failed — detection not completed");
            else
                m_sensorFoundLabel->setText(r.value("SENSOR_FOUND") == "yes"
                    ? "Yes" : "No sensor found by setup");
        }

        if (m_sensorNameLabel) {
            QString name = r.value("SENSOR_NAME");
            m_sensorNameLabel->setText(name.isEmpty() ? "—" : name);
        }

        if (m_sensorDriverLabel) {
            QString drv = r.value("DRIVER_LOADED", "none");
            m_sensorDriverLabel->setText(drv.isEmpty() ? "none" : drv);
        }

        if (m_sensorProxyLabel)
            m_sensorProxyLabel->setText(r.value("PROXY_RUNNING", "no") == "yes" ? "Running" : "Not running");

        if (m_sensorCapabilityLabel)
            m_sensorCapabilityLabel->setText(r.value("HAS_ACCELEROMETER", "unknown"));

        if (m_sensorOrientLabel) {
            QString o = r.value("ORIENTATION", "unknown");
            m_sensorOrientLabel->setText(o.isEmpty() ? "unknown" : o);
        }

        if (m_sensorHintLabel) {
            QString reason = r.value("REASON");
            QString hint   = r.value("HINT");
            QString ranAsRoot = r.value("RAN_AS_ROOT");

            // A permission-flavoured reason is worth surfacing even when
            // the sensor itself was found fine — it's usually *why* the
            // proxy won't stay running.
            if (ranAsRoot == "no" && r.value("PROXY_RUNNING") != "yes" && r.value("PROXY_INSTALLED") == "yes") {
                QString privNote = "The rotation setup was run without administrative "
                    "privileges. Kernel-module or system-service changes may require "
                    "authorisation via Admin Setup; do not run the entire "
                    "settings application as root.";
                reason = reason.isEmpty() ? "Insufficient privileges" : reason;
                hint = hint.isEmpty() ? privNote : hint + "\n" + privNote;
            }

            if (reason.isEmpty() && hint.isEmpty()) {
                m_sensorHintLabel->setVisible(false);
            } else {
                QString text = reason;
                if (!hint.isEmpty())
                    text += (text.isEmpty() ? QString() : QString("\n")) + hint;
                m_sensorHintLabel->setText(text);
                m_sensorHintLabel->setVisible(true);
            }
        }
    }
};

// -----------------------------------------------------
// Factory for osm-settings
// -----------------------------------------------------
extern "C" QWidget* make_page(QStackedWidget *stack)
{
    return new DisplayPage(stack);
}

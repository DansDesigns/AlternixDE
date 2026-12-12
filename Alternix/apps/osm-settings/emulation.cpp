#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QComboBox>
#include <QScrollArea>
#include <QScroller>
#include <QFrame>
#include <QStackedWidget>
#include <QProcess>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QSettings>
#include <QTextStream>
#include <QMessageBox>
#include <QInputDialog>
#include <QFileDialog>
#include <QStandardPaths>
#include <QElapsedTimer>
#include <QCoreApplication>
#include <QEventLoop>
#include <QStringList>
#include <QVector>
#include <unistd.h>

// -----------------------------------------------------
// Alternix compact button style (same as Storage page)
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
        "QPushButton:disabled { background:#3a3a3a; color:#777777; }"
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

// Selected/unselected look for the two-way choice buttons (runner, image type)
static void setToggled(QPushButton *b, bool on)
{
    if (!b) return;
    b->setStyleSheet(on
        ? QString("QPushButton {"
                  " background:#2f5f2f;"
                  " color:white;"
                  " border:2px solid #7CFC00;"
                  " border-radius:16px;"
                  " font-size:22px;"
                  " font-weight:bold;"
                  " padding:6px 16px;"
                  "}")
        : altBtnStyle("white"));
}

// Simple helper to grab stdout (ignore errors/exit code)
static QString runCmd(const QString &cmd, int timeoutMs = 5000)
{
    QProcess p;
    p.start("/bin/sh", {"-c", cmd});
    if (!p.waitForFinished(timeoutMs))
        p.kill();
    return QString::fromLocal8Bit(p.readAllStandardOutput()).trimmed();
}

// -----------------------------------------------------
// Root privileges for setup actions. Alternix must authorize privileged
// commands through osm-sudo's pattern/PIN flow, not passwordless sudo.
// This shell preamble authorizes Wine package installation actions.
// -----------------------------------------------------
static const char *SUDO_PREAMBLE =
    "if [ \"$(id -u)\" -eq 0 ]; then SUDOX=\"\"; "
    "elif command -v osm-sudo >/dev/null 2>&1; then SUDOX=\"osm-sudo\"; "
    "else echo 'ERROR: osm-sudo is not available.' >&2; exit 1; fi\n";

// -----------------------------------------------------
// Config — ~/.config/Alternix/osm-settings.conf (QSettings INI)
//   Emulation/Runner        = wine | proton
//   Emulation/ProtonBuild   = directory name of the selected Proton build
// -----------------------------------------------------
// Open the desktop that owns an emulation environment after an explicit
// launch from Settings. No group changes are needed during auto-start.
static void showEmulationDesktop(const QString &group)
{
    const QString qtileCmd = QStandardPaths::findExecutable("qtile");
    if (!qtileCmd.isEmpty()) {
        QProcess::startDetached(qtileCmd,
            QStringList() << "cmd-obj" << "-o" << "group" << group
                          << "-f" << "toscreen");
    }
}

static QSettings* cfg()
{
    static QSettings s(QDir::homePath() + "/.config/Alternix/osm-settings.conf",
                       QSettings::IniFormat);
    return &s;
}


static QString atlExecutable()
{
    // Prefer the runtime built and managed by Alternix so the Settings page
    // reports the same binary that the compatibility helper will launch.
    const QString managed = QDir::homePath()
        + "/.local/opt/Alternix/atl/bin/android-translation-layer";
    if (QFileInfo(managed).isExecutable())
        return managed;

    QString found = QStandardPaths::findExecutable("android-translation-layer");
    if (!found.isEmpty())
        return found;

    const QStringList candidates = {
        QDir::homePath() + "/.local/bin/android-translation-layer",
        "/usr/local/bin/android-translation-layer",
        "/usr/bin/android-translation-layer"
    };
    for (const QString &candidate : candidates)
        if (QFileInfo(candidate).isExecutable())
            return candidate;
    return QString();
}

static QString atlHelper()
{
    QString found = QStandardPaths::findExecutable("alternix-waydroid-session");
    if (!found.isEmpty())
        return found;
    const QStringList candidates = {
        QDir::homePath() + "/.local/bin/alternix-waydroid-session",
        "/usr/local/bin/alternix-waydroid-session",
        "/usr/bin/alternix-waydroid-session"
    };
    for (const QString &candidate : candidates)
        if (QFileInfo(candidate).isExecutable())
            return candidate;
    return QString();
}

static QString shellQuote(const QString &value)
{
    QString escaped = value;
    escaped.replace("'", "'\\''");
    return "'" + escaped + "'";
}

static QString protonRoot()   { return QDir::homePath() + "/.local/share/Alternix/proton"; }
static QString protonPrefix() { return QDir::homePath() + "/.local/share/Alternix/proton-prefix"; }
static QString protonTmpFile(){ return QDir::homePath() + "/.cache/Alternix/proton-dl.tar.gz"; }

struct ProtonBuild {
    QString name;   // GE-Proton9-20
    QString dir;    // full path to the directory containing the `proton` script
};

// Alternix-managed builds plus anything Steam already has installed.
static QVector<ProtonBuild> findProtonBuilds()
{
    QVector<ProtonBuild> out;
    QStringList roots;
    roots << protonRoot()
          << QDir::homePath() + "/.steam/root/compatibilitytools.d"
          << QDir::homePath() + "/.steam/steam/compatibilitytools.d"
          << QDir::homePath() + "/.local/share/Steam/compatibilitytools.d";

    QStringList seen;
    for (const QString &r : roots) {
        QDir d(r);
        if (!d.exists()) continue;
        const QStringList entries = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString &e : entries) {
            const QString full = d.absoluteFilePath(e);
            if (!QFile::exists(full + "/proton")) continue;
            if (seen.contains(e)) continue;
            seen << e;
            ProtonBuild b;
            b.name = e;
            b.dir  = full;
            out.append(b);
        }
    }
    return out;
}

// -----------------------------------------------------
// EmulationPage
// -----------------------------------------------------
class EmulationPage : public QWidget
{
public:
    explicit EmulationPage(QStackedWidget *stack);

private:
    QStackedWidget *m_stack = nullptr;   // osm-settings page stack
    QStackedWidget *m_inner = nullptr;   // main / windows setup / atl setup
    QLabel *m_title = nullptr;

    QLabel *m_atlInfo  = nullptr;
    QLabel *m_wineInfo = nullptr;

    // Windows apps setup page
    QLabel      *m_winStatus       = nullptr;
    QLabel      *m_winDetail       = nullptr;
    QPushButton *m_runnerWine      = nullptr;
    QPushButton *m_runnerProton    = nullptr;
    QComboBox   *m_protonCombo     = nullptr;
    QPushButton *m_btnInstallWine  = nullptr;
    QPushButton *m_btnGetProton    = nullptr;
    QPushButton *m_btnDelProton    = nullptr;
    QPushButton *m_btnConfigure    = nullptr;

    // Android Translation Layer setup page
    QLabel      *m_atlStatus       = nullptr;
    QLabel      *m_atlDetail       = nullptr;
    QPushButton *m_btnInstallATL   = nullptr;
    QPushButton *m_btnUpdateATL    = nullptr;
    QPushButton *m_btnVersionATL   = nullptr;
    QPushButton *m_btnInstallAPK   = nullptr;
    QPushButton *m_btnRemoveATL    = nullptr;

    // page construction
    QWidget *buildMainPage();
    QWidget *buildWindowsPage();
    QWidget *buildATLPage();
    void gotoPage(int idx);

    // helpers
    bool runCmdOk(const QString &cmd, QString &output, int timeoutMs = 30000);
    bool runTask(QLabel *status, const QString &busyText, const QString &cmd,
                 QString &output, int timeoutMs, const QString &progressFile = QString());
    void reportTask(QLabel *status, const QString &what, bool ok, const QString &output);

    QString buildATLInfoHtml();
    QString atlVersion();
    QString buildWineInfoHtml();

    void refreshATL();
    void refreshWine();
    void refreshWindowsPage();
    void refreshATLPage();

    void launchAPK();
    void stopATLApps();

    void stopWine();

    // setup actions
    void setRunner(const QString &runner);
    QString selectedProtonDir();
    void installWine();
    void downloadProton();
    void removeProton();
    void configureRunner();

    void installATL();
    void updateATL();
    void showATLVersion();
    void installAPK();
    void removeATL();
};

// -----------------------------------------------------
// Constructor
// -----------------------------------------------------
EmulationPage::EmulationPage(QStackedWidget *stack)
    : QWidget(stack), m_stack(stack)
{
    setStyleSheet("background:#282828; color:white; font-family:Sans;");

    QVBoxLayout *root = new QVBoxLayout(this);
    root->setContentsMargins(40, 40, 40, 40);
    root->setSpacing(10);

    // Title
    m_title = new QLabel("Emulation");
    m_title->setAlignment(Qt::AlignCenter);
    m_title->setStyleSheet("font-size:42px; font-weight:bold;");
    root->addWidget(m_title);

    // Main view / setup views
    m_inner = new QStackedWidget(this);
    m_inner->addWidget(buildMainPage());       // 0
    m_inner->addWidget(buildWindowsPage());    // 1
    m_inner->addWidget(buildATLPage());   // 2
    root->addWidget(m_inner);

    // Back button pinned at bottom — leaves a setup view first, then the page
    QPushButton *back = makeBtn("❮");
    back->setFixedSize(140, 60);
    connect(back, &QPushButton::clicked, this, [this]() {
        if (m_inner && m_inner->currentIndex() != 0) {
            gotoPage(0);
            return;
        }
        if (m_stack)
            m_stack->setCurrentIndex(0);
    });
    root->addWidget(back, 0, Qt::AlignCenter);

    // Older configurations may name a runner that is no longer supported.
    // Keep the Wine / Proton choice valid without touching their other settings.
    const QString savedRunner = cfg()->value("Emulation/Runner", "wine").toString();
    if (savedRunner != "wine" && savedRunner != "proton") {
        cfg()->setValue("Emulation/Runner", "wine");
        cfg()->sync();
    }

    // Initial info
    refreshATL();
    refreshWine();
}

// -----------------------------------------------------
// Main view
// -----------------------------------------------------
QWidget* EmulationPage::buildMainPage()
{
    // Scroll area (no visible scrollbars, kinetic scrolling)
    QScrollArea *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll->viewport(), QScroller::LeftMouseButtonGesture);

    QWidget *wrap = new QWidget(scroll);
    QVBoxLayout *wrapLay = new QVBoxLayout(wrap);
    wrapLay->setSpacing(10);
    wrapLay->setContentsMargins(0,0,0,0);

    // Outer big rounded card
    QFrame *outer = new QFrame(wrap);
    outer->setStyleSheet("QFrame { background:#3a3a3a; border-radius:40px; }");
    QVBoxLayout *outerLay = new QVBoxLayout(outer);
    outerLay->setContentsMargins(50, 30, 50, 30);
    outerLay->setSpacing(30);

    // =================================================
    // Android Translation Layer card
    // =================================================
    QFrame *cardATL = new QFrame(outer);
    cardATL->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *atlLay = new QVBoxLayout(cardATL);
    atlLay->setContentsMargins(30, 30, 30, 30);
    atlLay->setSpacing(16);

    QLabel *atlLabel = new QLabel("Android apps (ATL)");
    atlLabel->setAlignment(Qt::AlignCenter);
    atlLabel->setStyleSheet("font-size:28px; font-weight:bold;");
    atlLay->addWidget(atlLabel);

    m_atlInfo = new QLabel("Loading...");
    m_atlInfo->setWordWrap(true);
    m_atlInfo->setAlignment(Qt::AlignCenter);
    m_atlInfo->setStyleSheet(
        "QLabel { background:#3a3a3a; border-radius:20px; font-size:24px; padding:20px; }"
    );
    atlLay->addWidget(m_atlInfo);

    QHBoxLayout *atlBtnRow = new QHBoxLayout();
    atlBtnRow->setSpacing(16);
    QPushButton *atlLaunch = makeBtn("Launch APK");
    QPushButton *atlStop = makeBtn("Close Android apps", "#CC6666");
    atlBtnRow->addWidget(atlLaunch);
    atlBtnRow->addWidget(atlStop);
    atlLay->addLayout(atlBtnRow);

    QHBoxLayout *atlBtnRow2 = new QHBoxLayout();
    atlBtnRow2->setSpacing(16);
    QPushButton *atlSetup = makeBtn("Install / setup");
    QPushButton *atlRefresh = makeBtn("Refresh");
    atlBtnRow2->addWidget(atlSetup);
    atlBtnRow2->addWidget(atlRefresh);
    atlLay->addLayout(atlBtnRow2);

    outerLay->addWidget(cardATL);

    // =================================================
    // Windows apps card (Wine / Proton)
    // =================================================
    QFrame *cardWine = new QFrame(outer);
    cardWine->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *wineLay = new QVBoxLayout(cardWine);
    wineLay->setContentsMargins(30, 30, 30, 30);
    wineLay->setSpacing(16);

    QLabel *wineLabel = new QLabel("Windows apps (Wine / Proton)");
    wineLabel->setAlignment(Qt::AlignCenter);
    wineLabel->setStyleSheet("font-size:28px; font-weight:bold;");
    wineLay->addWidget(wineLabel);

    m_wineInfo = new QLabel("Loading...");
    m_wineInfo->setWordWrap(true);
    m_wineInfo->setAlignment(Qt::AlignCenter);
    m_wineInfo->setStyleSheet(
        "QLabel { background:#3a3a3a; border-radius:20px; font-size:24px; padding:20px; }"
    );
    wineLay->addWidget(m_wineInfo);

    QHBoxLayout *wineBtnRow = new QHBoxLayout();
    wineBtnRow->setSpacing(16);

    QPushButton *wineSetup = makeBtn("Install / setup");
    QPushButton *wineCfg   = makeBtn("Configure");

    wineBtnRow->addWidget(wineSetup);
    wineBtnRow->addWidget(wineCfg);
    wineLay->addLayout(wineBtnRow);

    QHBoxLayout *wineBtnRow2 = new QHBoxLayout();
    wineBtnRow2->setSpacing(16);

    QPushButton *wineStop    = makeBtn("Force-close", "#CC6666");
    QPushButton *wineRefresh = makeBtn("Refresh");

    wineBtnRow2->addWidget(wineStop);
    wineBtnRow2->addWidget(wineRefresh);
    wineLay->addLayout(wineBtnRow2);

    outerLay->addWidget(cardWine);

    // =================================================
    wrapLay->addWidget(outer);
    wrapLay->addStretch();

    scroll->setWidget(wrap);

    // Connections
    connect(atlLaunch,  &QPushButton::clicked, this, [this]() { launchAPK(); });
    connect(atlStop,    &QPushButton::clicked, this, [this]() { stopATLApps(); refreshATL(); });
    connect(atlRefresh, &QPushButton::clicked, this, [this]() { refreshATL(); });
    connect(atlSetup,   &QPushButton::clicked, this, [this]() { gotoPage(2); });

    connect(wineStop,    &QPushButton::clicked, this, [this]() { stopWine();   refreshWine(); });
    connect(wineRefresh, &QPushButton::clicked, this, [this]() { refreshWine(); });
    connect(wineSetup,   &QPushButton::clicked, this, [this]() { gotoPage(1); });
    connect(wineCfg,     &QPushButton::clicked, this, [this]() { configureRunner(); });

    return scroll;
}

// -----------------------------------------------------
// Windows apps setup view
// -----------------------------------------------------
QWidget* EmulationPage::buildWindowsPage()
{
    QScrollArea *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll->viewport(), QScroller::LeftMouseButtonGesture);

    QWidget *wrap = new QWidget(scroll);
    QVBoxLayout *wrapLay = new QVBoxLayout(wrap);
    wrapLay->setSpacing(10);
    wrapLay->setContentsMargins(0,0,0,0);

    QFrame *outer = new QFrame(wrap);
    outer->setStyleSheet("QFrame { background:#3a3a3a; border-radius:40px; }");
    QVBoxLayout *outerLay = new QVBoxLayout(outer);
    outerLay->setContentsMargins(50, 30, 50, 30);
    outerLay->setSpacing(30);

    // ---- Runner choice card ----
    QFrame *cardRunner = new QFrame(outer);
    cardRunner->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *rLay = new QVBoxLayout(cardRunner);
    rLay->setContentsMargins(30, 30, 30, 30);
    rLay->setSpacing(16);

    QLabel *rTitle = new QLabel("Run Windows apps with");
    rTitle->setAlignment(Qt::AlignCenter);
    rTitle->setStyleSheet("font-size:28px; font-weight:bold;");
    rLay->addWidget(rTitle);

    QLabel *rHelp = new QLabel(
        "Wine is the plain compatibility layer and is enough for most desktop "
        "programs. Proton adds DirectX translation for games. Proton is optional "
        "— leave this on Wine if you do not need it.");
    rHelp->setWordWrap(true);
    rHelp->setAlignment(Qt::AlignCenter);
    rHelp->setStyleSheet("QLabel { background:#3a3a3a; border-radius:20px; font-size:22px; padding:16px; }");
    rLay->addWidget(rHelp);

    QHBoxLayout *rRow = new QHBoxLayout();
    rRow->setSpacing(16);
    m_runnerWine   = makeBtn("Wine");
    m_runnerProton = makeBtn("Proton");
    rRow->addWidget(m_runnerWine);
    rRow->addWidget(m_runnerProton);
    rLay->addLayout(rRow);

    outerLay->addWidget(cardRunner);

    // ---- Status card ----
    QFrame *cardStatus = new QFrame(outer);
    cardStatus->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *sLay = new QVBoxLayout(cardStatus);
    sLay->setContentsMargins(30, 30, 30, 30);
    sLay->setSpacing(16);

    QLabel *sTitle = new QLabel("Status");
    sTitle->setAlignment(Qt::AlignCenter);
    sTitle->setStyleSheet("font-size:28px; font-weight:bold;");
    sLay->addWidget(sTitle);

    m_winDetail = new QLabel("Loading...");
    m_winDetail->setWordWrap(true);
    m_winDetail->setAlignment(Qt::AlignCenter);
    m_winDetail->setStyleSheet("QLabel { background:#3a3a3a; border-radius:20px; font-size:24px; padding:20px; }");
    sLay->addWidget(m_winDetail);

    // Last action result — never cleared automatically
    m_winStatus = new QLabel("");
    m_winStatus->setWordWrap(true);
    m_winStatus->setAlignment(Qt::AlignCenter);
    m_winStatus->setStyleSheet("QLabel { font-size:22px; }");
    m_winStatus->setVisible(false);
    sLay->addWidget(m_winStatus);

    outerLay->addWidget(cardStatus);

    // ---- Wine card ----
    QFrame *cardWine = new QFrame(outer);
    cardWine->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *wLay = new QVBoxLayout(cardWine);
    wLay->setContentsMargins(30, 30, 30, 30);
    wLay->setSpacing(16);

    QLabel *wTitle = new QLabel("Wine");
    wTitle->setAlignment(Qt::AlignCenter);
    wTitle->setStyleSheet("font-size:28px; font-weight:bold;");
    wLay->addWidget(wTitle);

    QHBoxLayout *wRow = new QHBoxLayout();
    wRow->setSpacing(16);
    m_btnInstallWine = makeBtn("Install Wine");
    m_btnConfigure   = makeBtn("Configure");
    wRow->addWidget(m_btnInstallWine);
    wRow->addWidget(m_btnConfigure);
    wLay->addLayout(wRow);

    outerLay->addWidget(cardWine);

    // ---- Proton card ----
    QFrame *cardProton = new QFrame(outer);
    cardProton->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *pLay = new QVBoxLayout(cardProton);
    pLay->setContentsMargins(30, 30, 30, 30);
    pLay->setSpacing(16);

    QLabel *pTitle = new QLabel("Proton builds");
    pTitle->setAlignment(Qt::AlignCenter);
    pTitle->setStyleSheet("font-size:28px; font-weight:bold;");
    pLay->addWidget(pTitle);

    m_protonCombo = new QComboBox(cardProton);
    m_protonCombo->setStyleSheet(
        "QComboBox {"
        " background:#3a3a3a; color:white; border:1px solid #222222;"
        " border-radius:16px; font-size:22px; padding:10px 16px; min-height:44px; }"
        "QComboBox::drop-down { width:44px; border:none; }"
        "QComboBox QAbstractItemView {"
        " background:#3a3a3a; color:white; font-size:22px;"
        " selection-background-color:#555555; }"
    );
    pLay->addWidget(m_protonCombo);

    QHBoxLayout *pRow = new QHBoxLayout();
    pRow->setSpacing(16);
    m_btnGetProton = makeBtn("Download Proton");
    m_btnDelProton = makeBtn("Remove", "#CC6666");
    pRow->addWidget(m_btnGetProton);
    pRow->addWidget(m_btnDelProton);
    pLay->addLayout(pRow);

    outerLay->addWidget(cardProton);

    wrapLay->addWidget(outer);
    wrapLay->addStretch();
    scroll->setWidget(wrap);

    connect(m_runnerWine,     &QPushButton::clicked, this, [this]() { setRunner("wine");   });
    connect(m_runnerProton,   &QPushButton::clicked, this, [this]() { setRunner("proton"); });
    connect(m_btnInstallWine, &QPushButton::clicked, this, [this]() { installWine();    });
    connect(m_btnConfigure,   &QPushButton::clicked, this, [this]() { configureRunner(); });
    connect(m_btnGetProton,   &QPushButton::clicked, this, [this]() { downloadProton(); });
    connect(m_btnDelProton,   &QPushButton::clicked, this, [this]() { removeProton();   });
    connect(m_protonCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
        if (!m_protonCombo) return;
        cfg()->setValue("Emulation/ProtonBuild", m_protonCombo->currentText());
        cfg()->sync();
        refreshWine();
    });

    return scroll;
}

// -----------------------------------------------------
// Android Translation Layer setup view
// -----------------------------------------------------
QWidget* EmulationPage::buildATLPage()
{
    QScrollArea *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll->viewport(), QScroller::LeftMouseButtonGesture);

    QWidget *wrap = new QWidget(scroll);
    QVBoxLayout *wrapLay = new QVBoxLayout(wrap);
    wrapLay->setSpacing(10);
    wrapLay->setContentsMargins(0,0,0,0);

    QFrame *outer = new QFrame(wrap);
    outer->setStyleSheet("QFrame { background:#3a3a3a; border-radius:40px; }");
    QVBoxLayout *outerLay = new QVBoxLayout(outer);
    outerLay->setContentsMargins(50, 30, 50, 30);
    outerLay->setSpacing(30);

    QFrame *cardStatus = new QFrame(outer);
    cardStatus->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *sLay = new QVBoxLayout(cardStatus);
    sLay->setContentsMargins(30, 30, 30, 30);
    sLay->setSpacing(16);

    QLabel *sTitle = new QLabel("Status");
    sTitle->setAlignment(Qt::AlignCenter);
    sTitle->setStyleSheet("font-size:28px; font-weight:bold;");
    sLay->addWidget(sTitle);

    m_atlDetail = new QLabel("Loading...");
    m_atlDetail->setWordWrap(true);
    m_atlDetail->setAlignment(Qt::AlignCenter);
    m_atlDetail->setStyleSheet("QLabel { background:#3a3a3a; border-radius:20px; font-size:24px; padding:20px; }");
    sLay->addWidget(m_atlDetail);

    m_atlStatus = new QLabel("");
    m_atlStatus->setWordWrap(true);
    m_atlStatus->setAlignment(Qt::AlignCenter);
    m_atlStatus->setStyleSheet("QLabel { font-size:22px; }");
    m_atlStatus->setVisible(false);
    sLay->addWidget(m_atlStatus);
    outerLay->addWidget(cardStatus);

    QFrame *cardRuntime = new QFrame(outer);
    cardRuntime->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *rLay = new QVBoxLayout(cardRuntime);
    rLay->setContentsMargins(30, 30, 30, 30);
    rLay->setSpacing(16);

    QLabel *rTitle = new QLabel("ATL runtime");
    rTitle->setAlignment(Qt::AlignCenter);
    rTitle->setStyleSheet("font-size:28px; font-weight:bold;");
    rLay->addWidget(rTitle);

    QLabel *rHelp = new QLabel(
        "Builds Android Translation Layer natively for this machine. ATL does not "
        "boot an Android image or run a container: each APK runs as its own Linux "
        "desktop application. The initial build is substantial, so low-memory SBCs "
        "use a conservative build-job limit. ATL is still evolving and some Android "
        "APIs are incomplete, so compatibility varies by app.");
    rHelp->setWordWrap(true);
    rHelp->setAlignment(Qt::AlignCenter);
    rHelp->setStyleSheet("QLabel { background:#3a3a3a; border-radius:20px; font-size:22px; padding:16px; }");
    rLay->addWidget(rHelp);

    QHBoxLayout *rRow = new QHBoxLayout();
    rRow->setSpacing(16);
    m_btnInstallATL = makeBtn("Build and install ATL");
    m_btnUpdateATL  = makeBtn("Update ATL");
    rRow->addWidget(m_btnInstallATL);
    rRow->addWidget(m_btnUpdateATL);
    rLay->addLayout(rRow);

    QHBoxLayout *rRow2 = new QHBoxLayout();
    rRow2->setSpacing(16);
    m_btnVersionATL = makeBtn("Version");
    m_btnRemoveATL  = makeBtn("Remove runtime", "#CC6666");
    rRow2->addWidget(m_btnVersionATL);
    rRow2->addWidget(m_btnRemoveATL);
    rLay->addLayout(rRow2);
    outerLay->addWidget(cardRuntime);

    QFrame *cardApps = new QFrame(outer);
    cardApps->setStyleSheet("QFrame { background:#444444; border-radius:30px; }");
    QVBoxLayout *aLay = new QVBoxLayout(cardApps);
    aLay->setContentsMargins(30, 30, 30, 30);
    aLay->setSpacing(16);

    QLabel *aTitle = new QLabel("Android applications");
    aTitle->setAlignment(Qt::AlignCenter);
    aTitle->setStyleSheet("font-size:28px; font-weight:bold;");
    aLay->addWidget(aTitle);

    QLabel *aHelp = new QLabel(
        "Choose an APK to register it with the Linux application menu. ATL uses "
        "the XDG desktop portal for its application launcher and stores each app's "
        "data separately in your Alternix user data directory.");
    aHelp->setWordWrap(true);
    aHelp->setAlignment(Qt::AlignCenter);
    aHelp->setStyleSheet("QLabel { background:#3a3a3a; border-radius:20px; font-size:22px; padding:16px; }");
    aLay->addWidget(aHelp);

    m_btnInstallAPK = makeBtn("Install APK into applications menu");
    aLay->addWidget(m_btnInstallAPK);
    outerLay->addWidget(cardApps);

    wrapLay->addWidget(outer);
    wrapLay->addStretch();
    scroll->setWidget(wrap);

    connect(m_btnInstallATL, &QPushButton::clicked, this, [this]() { installATL(); });
    connect(m_btnUpdateATL,  &QPushButton::clicked, this, [this]() { updateATL(); });
    connect(m_btnVersionATL, &QPushButton::clicked, this, [this]() { showATLVersion(); });
    connect(m_btnInstallAPK, &QPushButton::clicked, this, [this]() { installAPK(); });
    connect(m_btnRemoveATL,  &QPushButton::clicked, this, [this]() { removeATL(); });
    return scroll;
}

void EmulationPage::gotoPage(int idx)
{
    if (!m_inner) return;
    m_inner->setCurrentIndex(idx);

    if (m_title) {
        if (idx == 1)      m_title->setText("Windows apps");
        else if (idx == 2) m_title->setText("Android apps");
        else               m_title->setText("Emulation");
    }

    if (idx == 1) {
        refreshWindowsPage();
    } else if (idx == 2) {
        refreshATLPage();
    } else {
        refreshATL();
        refreshWine();
    }
}

// -----------------------------------------------------
// Helpers
// -----------------------------------------------------
bool EmulationPage::runCmdOk(const QString &cmd, QString &output, int timeoutMs)
{
    QProcess p;
    p.start("/bin/sh", {"-c", cmd});
    if (!p.waitForStarted(5000)) {
        output = "Could not start /bin/sh.";
        return false;
    }

    // Poll rather than block: waitForFinished() with no argument gives up after
    // 30s, and ~QProcess then kills a child that was still working normally.
    QElapsedTimer timer;
    timer.start();
    while (p.state() != QProcess::NotRunning) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        p.waitForFinished(50);
        if (timeoutMs > 0 && timer.elapsed() > timeoutMs) {
            p.kill();
            p.waitForFinished(2000);
            output = QString::fromLocal8Bit(p.readAllStandardOutput())
                   + QString::fromLocal8Bit(p.readAllStandardError())
                   + QString("\n\nTimed out after %1 seconds.").arg(timeoutMs / 1000);
            return false;
        }
    }

    output = QString::fromLocal8Bit(p.readAllStandardOutput())
           + QString::fromLocal8Bit(p.readAllStandardError());

    return (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0);
}

// Long-running setup task: same polling approach as runCmdOk, but the page is
// locked while it runs and the status label reports elapsed time (and bytes
// fetched, when progressFile is given) so a 20-minute download is not a
// frozen screen.
bool EmulationPage::runTask(QLabel *status, const QString &busyText, const QString &cmd,
                            QString &output, int timeoutMs, const QString &progressFile)
{
    QProcess p;
    p.start("/bin/sh", {"-c", cmd});
    if (!p.waitForStarted(5000)) {
        output = "Could not start /bin/sh.";
        return false;
    }

    setEnabled(false);
    if (status) {
        status->setVisible(true);
        status->setText(QString("<span style='color:#FFAA00;'>%1</span>").arg(busyText.toHtmlEscaped()));
    }

    QElapsedTimer timer;
    timer.start();
    qint64 lastTick = -1;
    bool timedOut = false;
    QByteArray captured;
    const int maxCaptured = 256 * 1024;
    auto readOutput = [&]() {
        captured += p.readAllStandardOutput();
        captured += p.readAllStandardError();
        if (captured.size() > maxCaptured)
            captured.remove(0, captured.size() - maxCaptured);
    };

    while (p.state() != QProcess::NotRunning) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        p.waitForFinished(50);
        // Drain pipes continuously: long-running setup tasks can otherwise
        // fill QProcess output buffers and deadlock.
        readOutput();

        const qint64 tick = timer.elapsed() / 500;
        if (status && tick != lastTick) {
            lastTick = tick;
            QString extra;
            if (!progressFile.isEmpty()) {
                QFileInfo fi(progressFile);
                if (fi.exists())
                    extra = QString(" — %1 MB").arg(fi.size() / (1024 * 1024));
            }
            status->setText(QString("<span style='color:#FFAA00;'>%1%2 (%3s)</span>")
                            .arg(busyText.toHtmlEscaped(), extra)
                            .arg(timer.elapsed() / 1000));
        }

        if (timeoutMs > 0 && timer.elapsed() > timeoutMs) {
            p.kill();
            p.waitForFinished(2000);
            timedOut = true;
            break;
        }
    }

    readOutput();
    output = QString::fromLocal8Bit(captured);

    setEnabled(true);

    if (timedOut) {
        output += QString("\n\nTimed out after %1 seconds.").arg(timeoutMs / 1000);
        return false;
    }

    return (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0);
}

// Result stays on screen until the next action replaces it.
void EmulationPage::reportTask(QLabel *status, const QString &what, bool ok, const QString &output)
{
    if (status) {
        status->setVisible(true);
        status->setText(ok
            ? QString("<span style='color:#7CFC00;'>%1: done.</span>").arg(what.toHtmlEscaped())
            : QString("<span style='color:#FF5555;'>%1: FAILED. See details below.</span>")
                  .arg(what.toHtmlEscaped()));
    }

    if (!ok) {
        QString tail = output.trimmed();
        if (tail.length() > 2000)
            tail = tail.right(2000);
        if (tail.isEmpty())
            tail = "(no output)";
        QMessageBox::warning(this, what + " failed", what + " failed.\n\n" + tail);
    }
}

// Report the actual upstream revision recorded by the Alternix build helper.
// ATL does not publish a reliable semantic version for every master commit;
// the helper reports the checked-out commit IDs and the build timestamp.
QString EmulationPage::atlVersion()
{
    const QString helper = atlHelper();
    if (helper.isEmpty())
        return "Alternix ATL helper is not installed.";
    return runCmd(shellQuote(helper) + " --version 2>&1", 10000);
}

// ATL status is based on the native executable and per-app processes.
QString EmulationPage::buildATLInfoHtml()
{
    const QString executable = atlExecutable();
    const QString version = atlVersion().toHtmlEscaped().replace("\n", "<br>");
    if (executable.isEmpty()) {
        return "ATL is not installed.<br>"
               "<span style='color:#FFAA00;'>Use Build and install ATL to compile the native runtime.</span><br>"
               "Version / upstream revision:<br>" + version;
    }

    const QString dataDir = QDir::homePath() + "/.local/share/Alternix/android-apps";
    const QDir installedDir(dataDir + "/_installed_apks_");
    const QStringList apks = installedDir.entryList(QStringList() << "*.apk", QDir::Files, QDir::Name);
    const QString running = runCmd("pgrep -u \"$(id -u)\" -fc '[a]ndroid-translation-layer' 2>/dev/null || true");
    const QString helper = atlHelper();

    QString html;
    html += "Runtime: <span style='color:#7CFC00;'>installed</span><br>";
    html += "Version / upstream revision:<br>" + version + "<br>";
    html += "Executable: " + executable.toHtmlEscaped() + "<br>";
    html += QString("Registered APKs: %1<br>").arg(apks.size());
    html += "Running Android apps: " + running.toHtmlEscaped() + "<br>";
    html += "App data: " + dataDir.toHtmlEscaped();
    if (helper.isEmpty())
        html += "<br><span style='color:#FF5555;'>Alternix ATL helper is missing from PATH.</span>";
    if (!QFileInfo::exists(dataDir))
        html += "<br><span style='color:#CCCCCC;'>App data will be created when the first APK is imported.</span>";
    return html;
}

void EmulationPage::showATLVersion()
{
    const QString version = atlVersion();
    QMessageBox::information(this, "Android Translation Layer version",
                             version.isEmpty() ? "No ATL version information is available." : version);
}

// Deeper Wine/Proton info (wineserver based)
QString EmulationPage::buildWineInfoHtml()
{
    const QString runner = cfg()->value("Emulation/Runner", "wine").toString();
    const QVector<ProtonBuild> builds = findProtonBuilds();
    const QString protonDir = selectedProtonDir();

    QString hasWine = runCmd("command -v wine >/dev/null 2>&1 && echo yes || echo no");
    const bool wineOk = (hasWine.trimmed() == "yes");

    if (!wineOk && builds.isEmpty()) {
        return "No Windows compatibility layer installed.<br>"
               "<span style='color:#FFAA00;'>Use Install / setup to add Wine, "
               "and optionally Proton.</span>";
    }

    QString running = runCmd("pidof wineserver >/dev/null 2>&1 && echo running || echo stopped");
    QString backend = runCmd("if [ -n \"$WAYLAND_DISPLAY\" ]; then echo Wayland; "
                             "elif [ -n \"$DISPLAY\" ]; then echo X11; "
                             "else echo Unknown; fi");
    QString runColor = (running.trimmed() == "running") ? "#7CFC00" : "#CCCCCC";

    QString html;

    if (runner == "proton") {
        if (protonDir.isEmpty()) {
            html += "<span style='color:#FF5555;'>Runner: Proton — no Proton build "
                    "installed.</span><br>";
        } else {
            html += QString("Runner: <span style='color:#7CFC00;'>Proton (%1)</span><br>")
                    .arg(QFileInfo(protonDir).fileName().toHtmlEscaped());
        }
    } else {
        html += "Runner: <b>Wine</b><br>";
    }

    if (wineOk) {
        QString version = runCmd("wine --version 2>/dev/null");
        html += "Wine: " + version.toHtmlEscaped() + "<br>";
    } else {
        html += "<span style='color:#FF5555;'>Wine: not installed</span><br>";
    }

    html += QString("Proton builds installed: %1<br>").arg(builds.size());
    html += QString("Wineserver: <span style='color:%1;'>%2</span><br>")
            .arg(runColor, running.toHtmlEscaped());

    if (runner == "proton" && !protonDir.isEmpty())
        html += "Prefix: " + (protonPrefix() + "/pfx").toHtmlEscaped() + "<br>";
    else
        html += "Prefix: " + runCmd("printf \"%s\" \"${WINEPREFIX:-$HOME/.wine}\" 2>/dev/null")
                             .toHtmlEscaped() + "<br>";

    html += "Graphics backend: " + backend.toHtmlEscaped();

    if (runner == "proton" && protonDir.isEmpty())
        html += "<br><span style='color:#FFAA00;'>Windows apps will fall back to Wine "
                "until a Proton build is downloaded.</span>";

    return html;
}

// -----------------------------------------------------
// Refresh functions
// -----------------------------------------------------
void EmulationPage::refreshATL()
{
    if (m_atlInfo)
        m_atlInfo->setText(buildATLInfoHtml());
}

void EmulationPage::refreshWine()
{
    if (m_wineInfo)
        m_wineInfo->setText(buildWineInfoHtml());
}

void EmulationPage::refreshWindowsPage()
{
    const QString runner = cfg()->value("Emulation/Runner", "wine").toString();
    setToggled(m_runnerWine,   runner != "proton");
    setToggled(m_runnerProton, runner == "proton");

    const QVector<ProtonBuild> builds = findProtonBuilds();
    const QString saved = cfg()->value("Emulation/ProtonBuild").toString();

    if (m_protonCombo) {
        m_protonCombo->blockSignals(true);
        m_protonCombo->clear();
        for (const ProtonBuild &b : builds)
            m_protonCombo->addItem(b.name);
        if (builds.isEmpty()) {
            m_protonCombo->addItem("none installed");
            m_protonCombo->setEnabled(false);
        } else {
            m_protonCombo->setEnabled(true);
            int idx = m_protonCombo->findText(saved);
            m_protonCombo->setCurrentIndex(idx >= 0 ? idx : 0);
        }
        m_protonCombo->blockSignals(false);
    }

    const bool wineOk =
        (runCmd("command -v wine >/dev/null 2>&1 && echo yes || echo no").trimmed() == "yes");

    if (m_btnInstallWine)
        m_btnInstallWine->setText(wineOk ? "Reinstall Wine" : "Install Wine");
    if (m_btnDelProton)
        m_btnDelProton->setEnabled(!builds.isEmpty());
    if (m_btnConfigure)
        m_btnConfigure->setEnabled(wineOk || !builds.isEmpty());

    if (m_winDetail)
        m_winDetail->setText(buildWineInfoHtml());

    refreshWine();
}

void EmulationPage::refreshATLPage()
{
    const bool installed = !atlExecutable().isEmpty();
    const QString managed = QDir::homePath()
        + "/.local/opt/Alternix/atl/bin/android-translation-layer";
    const bool managedInstall = QFileInfo(managed).isExecutable();
    if (m_btnInstallATL)
        m_btnInstallATL->setText(managedInstall ? "Rebuild / update ATL" : "Build and install ATL");
    if (m_btnInstallAPK)
        m_btnInstallAPK->setEnabled(installed);
    if (m_btnUpdateATL)
        m_btnUpdateATL->setEnabled(!atlHelper().isEmpty());
    if (m_btnVersionATL)
        m_btnVersionATL->setEnabled(!atlHelper().isEmpty());
    // Do not offer to remove a runtime installed by the OS package manager.
    if (m_btnRemoveATL)
        m_btnRemoveATL->setEnabled(managedInstall);
    if (m_atlDetail)
        m_atlDetail->setText(buildATLInfoHtml());
    refreshATL();
}

// -----------------------------------------------------
// Android Translation Layer launch/stop actions
// -----------------------------------------------------
void EmulationPage::launchAPK()
{
    const QString apk = QFileDialog::getOpenFileName(
        this, "Launch Android APK", QDir::homePath(), "Android packages (*.apk)");
    if (apk.isEmpty())
        return;

    const QString helper = atlHelper();
    if (helper.isEmpty()) {
        QMessageBox::warning(this, "ATL helper missing",
            "alternix-waydroid-session is not installed or executable.\n\n"
            "Install the updated helper in /usr/local/bin.");
        return;
    }
    if (atlExecutable().isEmpty()) {
        QMessageBox::warning(this, "ATL is not installed",
            "Build and install Android Translation Layer from Install / setup first.");
        return;
    }

    // The helper first switches Qtile to group 2 (Android), then execs ATL.
    // This keeps Settings launches consistent with menu-installed APKs.
    if (!QProcess::startDetached(helper, QStringList() << "--launch" << apk)) {
        QMessageBox::warning(this, "Could not launch APK",
            "Alternix could not start Android Translation Layer.");
        return;
    }
    if (m_atlStatus) {
        m_atlStatus->setVisible(true);
        m_atlStatus->setText(QString("<span style='color:#7CFC00;'>Launching %1.</span>")
                             .arg(QFileInfo(apk).fileName().toHtmlEscaped()));
    }
    refreshATL();
}

void EmulationPage::stopATLApps()
{
    const QString helper = atlHelper();
    if (helper.isEmpty()) {
        QMessageBox::warning(this, "ATL helper missing",
            "alternix-waydroid-session is not installed or executable.");
        return;
    }
    QString output;
    const bool ok = runTask(m_atlStatus, "Closing Android apps",
                            QString("\"%1\" --stop").arg(helper), output, 30000);
    reportTask(m_atlStatus, "Close Android apps", ok, output);
    refreshATLPage();
}

// Wine has no lifecycle to start — wineserver spawns on demand when a Windows
// program runs and exits on its own. Only the force-close escape hatch remains.
void EmulationPage::stopWine()
{
    if (runCmd("pidof wineserver >/dev/null 2>&1 && echo running || echo stopped")
            .trimmed() != "running")
        return;   // nothing running is not an error

    QString out;
    bool ok = runCmdOk("wineserver -k", out, 15000);
    if (!ok) {
        QMessageBox::warning(
            this,
            "Force-close failed",
            "Could not close the running Windows programs.\n\n" + out
        );
    }
}

// -----------------------------------------------------
// Windows apps setup actions
// -----------------------------------------------------
void EmulationPage::setRunner(const QString &runner)
{
    if (runner != "wine" && runner != "proton")
        return;
    if (runner == "proton" && selectedProtonDir().isEmpty()) {
        QMessageBox::warning(
            this,
            "No Proton installed",
            "No Proton build is installed.\n\n"
            "Use 'Download Proton' first, then select Proton here."
        );
        return;
    }

    cfg()->setValue("Emulation/Runner", runner);
    cfg()->sync();
    refreshWindowsPage();
}

QString EmulationPage::selectedProtonDir()
{
    const QVector<ProtonBuild> builds = findProtonBuilds();
    if (builds.isEmpty())
        return QString();

    const QString saved = cfg()->value("Emulation/ProtonBuild").toString();
    for (const ProtonBuild &b : builds)
        if (b.name == saved)
            return b.dir;

    return builds.first().dir;
}

void EmulationPage::installWine()
{
    // 32-bit support is a separate step: if the i386 architecture cannot be
    // added the 64-bit install must still succeed, with a loud warning.
    const QString cmd = QString(SUDO_PREAMBLE) +
        "set -e\n"
        "$SUDOX dpkg --add-architecture i386 || echo \"WARNING: could not add the i386 architecture; 32-bit Windows programs will not run.\"\n"
        "$SUDOX env DEBIAN_FRONTEND=noninteractive apt-get update\n"
        "$SUDOX env DEBIAN_FRONTEND=noninteractive apt-get -y install wine wine64 winbind\n"
        "$SUDOX env DEBIAN_FRONTEND=noninteractive apt-get -y install wine32:i386 "
        "|| echo \"WARNING: wine32:i386 could not be installed; 32-bit Windows programs will not run.\"\n";

    QString out;
    const bool ok = runTask(m_winStatus, "Installing Wine", cmd, out, 30 * 60 * 1000);
    reportTask(m_winStatus, "Install Wine", ok, out);
    refreshWindowsPage();
}

void EmulationPage::downloadProton()
{
    // Release list straight from the GitHub API — no extra tooling, just the
    // download URLs pulled out with grep.
    const QString listCmd =
        "if command -v curl >/dev/null 2>&1; then "
        "  curl -sL \"https://api.github.com/repos/GloriousEggroll/proton-ge-custom/releases?per_page=10\"; "
        "elif command -v wget >/dev/null 2>&1; then "
        "  wget -qO- \"https://api.github.com/repos/GloriousEggroll/proton-ge-custom/releases?per_page=10\"; "
        "else echo NO_DOWNLOADER; fi "
        "| grep -o 'https://[^\"]*GE-Proton[^\"]*\\.tar\\.gz' | head -n 8";

    QString listOut;
    const bool listOk = runTask(m_winStatus, "Checking for Proton builds", listCmd, listOut, 60 * 1000);

    QStringList urls = listOut.split('\n', Qt::SkipEmptyParts);
    for (QString &u : urls) u = u.trimmed();

    if (!listOk || urls.isEmpty()) {
        if (m_winStatus) {
            m_winStatus->setVisible(true);
            m_winStatus->setText("<span style='color:#FF5555;'>Could not get the Proton "
                                 "build list.</span>");
        }
        QMessageBox::warning(
            this,
            "Proton download failed",
            "Could not get the list of Proton builds.\n\n"
            "Check the network connection, and that curl or wget is installed.\n\n"
            + listOut.right(1000)
        );
        return;
    }

    QStringList names;
    for (const QString &u : urls) {
        QString n = u.section('/', -1);
        n.remove(".tar.gz");
        names << n;
    }

    bool chosen = false;
    const QString pick = QInputDialog::getItem(
        this, "Download Proton", "Proton build to install:", names, 0, false, &chosen);
    if (!chosen || pick.isEmpty())
        return;

    const int idx = names.indexOf(pick);
    if (idx < 0)
        return;

    const QString url = urls.at(idx);

    const QString dlCmd = QString(
        "set -e\n"
        "DEST=\"%1\"\n"
        "TMP=\"%2\"\n"
        "mkdir -p \"$DEST\"\n"
        "mkdir -p \"$(dirname \"$TMP\")\"\n"
        "rm -f \"$TMP\"\n"
        "if command -v curl >/dev/null 2>&1; then curl -L --fail -o \"$TMP\" \"%3\"; "
        "else wget -O \"$TMP\" \"%3\"; fi\n"
        "tar -xf \"$TMP\" -C \"$DEST\"\n"
        "rm -f \"$TMP\"\n"
    ).arg(protonRoot(), protonTmpFile(), url);

    QString out;
    const bool ok = runTask(m_winStatus, "Downloading " + pick, dlCmd, out,
                            60 * 60 * 1000, protonTmpFile());
    reportTask(m_winStatus, "Download " + pick, ok, out);

    if (ok) {
        cfg()->setValue("Emulation/ProtonBuild", pick);
        cfg()->sync();
    }
    refreshWindowsPage();
}

void EmulationPage::removeProton()
{
    if (!m_protonCombo || !m_protonCombo->isEnabled())
        return;

    const QString name = m_protonCombo->currentText();
    QString dir;
    const QVector<ProtonBuild> builds = findProtonBuilds();
    for (const ProtonBuild &b : builds)
        if (b.name == name) { dir = b.dir; break; }

    if (dir.isEmpty())
        return;

    // Only remove builds Alternix installed — leave Steam's own copies alone.
    if (!dir.startsWith(protonRoot() + "/")) {
        QMessageBox::warning(
            this,
            "Cannot remove",
            name + " was not installed by Alternix.\n\n"
            "It lives in a Steam folder and has to be removed from Steam."
        );
        return;
    }

    if (QMessageBox::question(this, "Remove Proton",
                              "Remove " + name + "?\n\nWindows programs using it will stop working.",
                              QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No) != QMessageBox::Yes)
        return;

    QString out;
    const bool ok = runTask(m_winStatus, "Removing " + name,
                            QString("rm -rf \"%1\"").arg(dir), out, 5 * 60 * 1000);
    reportTask(m_winStatus, "Remove " + name, ok, out);

    if (ok && cfg()->value("Emulation/ProtonBuild").toString() == name) {
        cfg()->remove("Emulation/ProtonBuild");
        if (findProtonBuilds().isEmpty())
            cfg()->setValue("Emulation/Runner", "wine");
        cfg()->sync();
    }
    refreshWindowsPage();
}

// winecfg, run through whichever runner is selected.
void EmulationPage::configureRunner()
{
    const QString runner    = cfg()->value("Emulation/Runner", "wine").toString();
    const QString protonDir = selectedProtonDir();

    if (runner == "proton" && !protonDir.isEmpty()) {
        if (runCmd("command -v python3 >/dev/null 2>&1 && echo yes || echo no").trimmed() != "yes") {
            QMessageBox::warning(
                this,
                "Proton cannot run",
                "python3 is not installed.\n\n"
                "Proton needs python3 to start."
            );
            return;
        }

        const QString cmd = QString(
            "export STEAM_COMPAT_DATA_PATH=\"%1\"\n"
            "export STEAM_COMPAT_CLIENT_INSTALL_PATH=\"$HOME/.steam/steam\"\n"
            "mkdir -p \"$STEAM_COMPAT_DATA_PATH\" \"$STEAM_COMPAT_CLIENT_INSTALL_PATH\"\n"
            "\"%2/proton\" run winecfg >/dev/null 2>&1\n"
        ).arg(protonPrefix(), protonDir);

        if (QProcess::startDetached("/bin/sh", QStringList() << "-c" << cmd))
            showEmulationDesktop("3");
        return;
    }

    if (runCmd("command -v winecfg >/dev/null 2>&1 && echo yes || echo no").trimmed() != "yes") {
        QMessageBox::warning(
            this,
            "Wine not installed",
            "winecfg was not found.\n\n"
            "Install Wine on the Windows apps setup page first."
        );
        return;
    }

    if (QProcess::startDetached("/bin/sh", QStringList() << "-c" << "winecfg >/dev/null 2>&1"))
        showEmulationDesktop("3");
}

// -----------------------------------------------------
// Android Translation Layer setup actions
// -----------------------------------------------------
void EmulationPage::installATL()
{
    const QString helper = atlHelper();
    if (helper.isEmpty()) {
        QMessageBox::warning(this, "ATL helper missing",
            "alternix-waydroid-session is not installed or executable.\n\n"
            "Install the updated helper in /usr/local/bin before building ATL.");
        return;
    }

    QString out;
    const QString cmd = QString("\"%1\" --install-runtime").arg(helper);
    // Native ART/ATL builds are very large and can take several hours on a CM4.
    // Keep the task alive until completion rather than imposing a short timeout.
    const bool ok = runTask(m_atlStatus, "Building Android Translation Layer", cmd, out, 0);
    reportTask(m_atlStatus, "Build and install ATL", ok, out);
    refreshATLPage();
}

void EmulationPage::updateATL()
{
    const QString helper = atlHelper();
    if (helper.isEmpty()) {
        QMessageBox::warning(this, "ATL helper missing",
            "alternix-waydroid-session is not installed or executable.");
        return;
    }

    QString out;
    const QString cmd = shellQuote(helper) + " --update-runtime";
    // Updating rebuilds the native stack after fast-forwarding upstream source.
    // It is intentionally allowed to run without a short timeout on CM4-class SBCs.
    const bool ok = runTask(m_atlStatus, "Updating Android Translation Layer", cmd, out, 0);
    reportTask(m_atlStatus, "Update ATL", ok, out);
    refreshATLPage();
}

void EmulationPage::installAPK()
{
    if (atlExecutable().isEmpty()) {
        QMessageBox::warning(this, "ATL is not installed",
            "Build and install Android Translation Layer first.");
        return;
    }

    const QString apk = QFileDialog::getOpenFileName(
        this, "Install Android APK", QDir::homePath(), "Android packages (*.apk)");
    if (apk.isEmpty())
        return;

    const QString helper = atlHelper();
    if (helper.isEmpty()) {
        QMessageBox::warning(this, "ATL helper missing",
            "alternix-waydroid-session is not installed or executable.");
        return;
    }

    QString out;
    const QString cmd = QString("\"%1\" --install %2")
                            .arg(helper, shellQuote(apk));
    const bool ok = runTask(m_atlStatus, "Registering Android application", cmd, out,
                            5 * 60 * 1000);
    reportTask(m_atlStatus, "Install APK", ok, out);
    refreshATLPage();
}

void EmulationPage::removeATL()
{
    if (QMessageBox::question(
            this, "Remove ATL runtime",
            "Remove the installed ATL runtime and its build checkout?\n\n"
            "Imported APKs, Android app data and desktop launchers will be left in place.\n"
            "Those launchers will work again after ATL is installed at the same path.\n"
            "Running Android apps will be closed first.",
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;

    const QString helper = atlHelper();
    if (helper.isEmpty()) {
        QMessageBox::warning(this, "ATL helper missing",
            "alternix-waydroid-session is not installed or executable.");
        return;
    }

    QString out;
    const QString cmd = QString("\"%1\" --remove-runtime").arg(helper);
    const bool ok = runTask(m_atlStatus, "Removing ATL runtime", cmd, out, 5 * 60 * 1000);
    reportTask(m_atlStatus, "Remove ATL runtime", ok, out);
    refreshATLPage();
}

// -----------------------------------------------------
// Factory for osm-settings
// -----------------------------------------------------
extern "C" QWidget* make_page(QStackedWidget *stack)
{
    return new EmulationPage(stack);
}

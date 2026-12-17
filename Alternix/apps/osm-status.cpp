#include <QApplication>
#include <QCoreApplication>
#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QFrame>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QGraphicsDropShadowEffect>
#include <QMouseEvent>
#include <QTouchEvent>
#include <QLockFile>
#include <QDir>
#include <QDebug>
#include <QPropertyAnimation>
#include <QCryptographicHash>
#include <QPointer>
#include <QEasingCurve>
#include <QFile>
#include <QFileInfo>
#include <QFileInfoList>
#include <QDateTime>
#include <QTextStream>
#include <QPainter>
#include <QRegularExpression>
#include <QSettings>
#include <QMap>
#include <QSet>
#include <QStandardPaths>
#include <QProcess>

#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusConnectionInterface>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusVariant>
#include <QtDBus/QDBusVirtualObject>
#include <QtDBus/QDBusArgument>
#include <QtDBus/QDBusMetaType>

#include <functional>
#include <algorithm>
#include <memory>

// Keep Xlib AFTER every Qt and C++ header. Xlib exports macros such as
// None, Status and Unsorted that corrupt Qt5's QUrl/QTextStream/QDir enums
// when Qt headers are parsed after Xlib (Devuan/XLibre build failure).
#include <X11/Xlib.h>
// These are not used by this overlay; don't leak them into Qt expressions.
#ifdef None
#  undef None
#endif
#ifdef Status
#  undef Status
#endif
#ifdef Unsorted
#  undef Unsorted
#endif

// XLibre/XRandR can change the X11 root size before Qt5 publishes the new
// QScreen geometry.  Query the live server root for a single-display tablet;
// preserve Qt's per-monitor geometry on multi-display desktops.
static QRect alternixActiveScreenGeometry() {
    QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen) return QRect();
    const QRect qtGeometry = screen->geometry();
    if (QGuiApplication::screens().size() != 1) return qtGeometry;
    static Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) return qtGeometry;
    Window returnedRoot = 0;
    int x = 0, y = 0;
    unsigned int width = 0, height = 0, border = 0, depth = 0;
    if (XGetGeometry(dpy, DefaultRootWindow(dpy), &returnedRoot,
                     &x, &y, &width, &height, &border, &depth) &&
        width > 0 && height > 0) {
        return QRect(0, 0, int(width), int(height));
    }
    return qtGeometry;
}

// This marker protocol is shared with osm-lockscreen / osm-power. It
// identifies a *live* owner, not merely a stale file left in ~/.cache.
static QString statusOverlayMarkerPath(const QString &name) {
    const QByteArray display = qgetenv("DISPLAY").isEmpty()
        ? qgetenv("WAYLAND_DISPLAY") : qgetenv("DISPLAY");
    const QByteArray session = QCryptographicHash::hash(display, QCryptographicHash::Sha256)
                                   .toHex().left(16);
    const QString dir = QDir::homePath() + "/.cache/Alternix/overlay-locks";
    QDir().mkpath(dir);
    return dir + "/" + name + "-" + QString::fromLatin1(session) + ".lock";
}

static bool statusOverlayMarkerActive(const QString &name) {
    const QString marker = statusOverlayMarkerPath(name);
    if (!QFileInfo::exists(marker)) return false;
    QLockFile probe(marker);
    probe.setStaleLockTime(0);
    if (probe.tryLock(0)) {
        probe.unlock();
        return false;
    }
    return probe.error() == QLockFile::LockFailedError;
}

static bool statusSessionLocked() {
    return statusOverlayMarkerActive(QStringLiteral("osm-lockscreen"));
}

// Persistent activation trace for diagnosing overlay input/z-order on the device.
static void logStatusActivation(const QString &message) {
    const QString dir = QDir::homePath() + "/.cache/osm-status";
    QDir().mkpath(dir);
    QFile f(dir + "/activation.log");
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return;
    QTextStream out(&f);
    out << QDateTime::currentDateTime().toString(Qt::ISODateWithMs)
        << "  " << message << "\n";
    out.flush();
}

// ───────────────────────────────────────────── Structures

struct NotificationInfo {
    QString title;
    QString body;
    QString path;
    QString sound;     // "" = default, "none" = silent, else file path
    QDateTime when;
};

// ───────────────────────────────────────────── Sounds
// Default sound files (wav, ogg, flac, or mp3 – drop your own here):
//   ~/.config/Alternix/sounds/notify.*   – ordinary notifications
//   ~/.config/Alternix/sounds/alarm.*    – alarms / critical

static QString soundDirPath() {
    return QDir::homePath() + "/.config/Alternix/sounds";
}

static void playSoundFile(const QString &file) {
    if (file.isEmpty() || !QFile::exists(file))
        return;

    QString q = "'" + QString(file).replace("'", "'\\''") + "'";
    QString ext = QFileInfo(file).suffix().toLower();

    // pick players by format:
    //  mp3            → mpg123, cvlc fallback
    //  wav/ogg/flac/… → paplay (libsndfile), aplay, cvlc fallback
    QString cmd;
    if (ext == "mp3")
        cmd = QString("mpg123 -q %1 2>/dev/null || "
                      "cvlc --play-and-exit --intf dummy %1 2>/dev/null").arg(q);
    else
        cmd = QString("paplay %1 2>/dev/null || aplay -q %1 2>/dev/null || "
                      "cvlc --play-and-exit --intf dummy %1 2>/dev/null").arg(q);

    QProcess::startDetached("sh", QStringList() << "-c" << cmd);
}

// Same playback chain as playSoundFile(), but run synchronously so the
// caller can see whether it actually succeeded (used by the boot-sound
// retry logic below, where PulseAudio may not be up yet).
static bool playSoundFileSync(const QString &file, QString *errOut = nullptr) {
    if (file.isEmpty() || !QFile::exists(file)) {
        if (errOut) *errOut = "file missing: " + file;
        return false;
    }

    QString q = "'" + QString(file).replace("'", "'\\''") + "'";
    QString ext = QFileInfo(file).suffix().toLower();
    QString cmd = (ext == "mp3")
        ? QString("mpg123 -q %1 2>&1 || cvlc --play-and-exit --intf dummy %1 2>&1").arg(q)
        : QString("paplay %1 2>&1 || aplay -q %1 2>&1 || "
                  "cvlc --play-and-exit --intf dummy %1 2>&1").arg(q);

    QProcess p;
    p.start("sh", QStringList() << "-c" << cmd);
    bool finished = p.waitForFinished(8000);
    bool ok = finished && p.exitStatus() == QProcess::NormalExit
                       && p.exitCode() == 0;
    if (errOut) {
        *errOut = finished
            ? QString("exit %1: %2").arg(p.exitCode())
                                     .arg(QString::fromUtf8(p.readAllStandardOutput()).trimmed())
            : "timed out (8s)";
    }
    return ok;
}

// Small append-only log so boot-sound issues can be diagnosed without
// a debugger attached — cat ~/.cache/osm-status/boot-sound.log
static void logBoot(const QString &line) {
    QDir d(QDir::homePath() + "/.cache/osm-status");
    if (!d.exists()) d.mkpath(".");
    QFile f(d.absoluteFilePath("boot-sound.log"));
    if (!f.open(QIODevice::Append | QIODevice::Text))
        return;
    QTextStream out(&f);
    out << QDateTime::currentDateTime().toString(Qt::ISODate) << "  " << line << "\n";
}

//----------------------------------- Launchers ------------------------
// onboard and ulauncher both grab focus / paint over the screen for a
// moment on first launch, which visibly blocks the lock screen if they're
// started straight from qtile's autostart (before the login sound has even
// fired). Launching them from here instead — right where the boot sound
// starts its attempt, once osm-lockd has actually confirmed the unlock —
// means they never appear before the sound, only alongside or after it.
// startDetached so a slow-to-init onboard/ulauncher can't stall the
// boot-sound retry loop below.
static void launchLoginApps() {
    if (!QProcess::startDetached("onboard", QStringList()))
        logBoot("launchLoginApps: failed to start onboard");
    if (!QProcess::startDetached("ulauncher", QStringList()))
        logBoot("launchLoginApps: failed to start ulauncher");
    if (!QProcess::startDetached("python3", QStringList() << "/usr/bin/rounded_corners"))
        logBoot("launchLoginApps: failed to start rounded_corners");
}

// find notify.* / alarm.* / boot.* in the given sounds subfolder, any
// supported format. subDir matches ui.cpp's picker: "boot" or
// "notifications".
static QString findDefaultSound(const QString &baseName, const QString &subDir) {
    static const QStringList exts = {"wav", "ogg", "flac", "mp3"};
    for (const QString &e : exts) {
        QString p = soundDirPath() + "/" + subDir + "/" + baseName + "." + e;
        if (QFile::exists(p)) return p;
    }
    return QString();
}

// sound: "" → default by kind, "none" → silent, path → that file
static void playNotificationSound(const QString &sound, bool alarmish) {
    if (sound.compare("none", Qt::CaseInsensitive) == 0)
        return;
    if (!sound.isEmpty() && QFile::exists(sound)) {
        playSoundFile(sound);
        return;
    }

    // General (non-alarm) notifications with no sound of their own use
    // whatever's picked on the UI page's Notification Sound card, same
    // pattern as Sound/BootSound for the login sound.
    if (!alarmish) {
        QSettings cfg(QDir::homePath() + "/.config/Alternix/osm-settings.conf",
                      QSettings::IniFormat);
        QString chosen = cfg.value("Sound/NotificationSound").toString().trimmed();
        if (!chosen.isEmpty()) {
            QString p = chosen.startsWith('/')
                ? chosen : soundDirPath() + "/notifications/" + chosen;
            if (QFile::exists(p)) {
                playSoundFile(p);
                return;
            }
        }
    }

    QString def = alarmish ? findDefaultSound("alarm", "notifications") : QString();
    if (def.isEmpty())
        def = findDefaultSound("notify", "notifications");   // general default / fallback
    playSoundFile(def);
}

class StatusPanel;
class NotificationCard;
class OverlayRoot;         // forward
class NotificationBadge;   // forward

// ───────────────────────────────────────────── StatusPanel

class StatusPanel : public QWidget {
public:
    explicit StatusPanel(QWidget *parent=nullptr);

    void refreshNotifications();
    QGraphicsDropShadowEffect *shadow() const { return m_shadow; }
    void removeNotification(const QString &path);
    void resizeToItems(int count);
    void syncScreenGeometry(const QRect &screen);

    // overlay width from edge of screen
    int computeRequiredWidth(const QStringList &titles) {
        // fixed horizontal overhead around the title text:
        // outer margin 20 + inner 32 + list 15 + card 20 + time 64
        // + close 48 + spacings + text margins ≈ 260
        int base = 280;
        QFont f;
        f.setPixelSize(28);        // matches the card title style
        f.setBold(true);
        QFontMetrics fm(f);
        int max = 0;
        for (const QString &t : titles)
            max = qMax(max, fm.horizontalAdvance(t));
        return base + max;
    }

    void setCloseCallback(std::function<void()> fn) { onClose = fn; }

    int notificationCount() const { return m_notificationCount; }
    bool readOnly() const { return m_readOnly; }
    void setReadOnly(bool enabled);

public:
    std::function<void()>    onClose;
    std::function<void(int)> onCountChanged;

private:
    QWidget     *m_inner;
    QWidget     *m_content;
    QVBoxLayout *m_list;
    int          m_width;
    int          m_maxH;
    QString      m_dirPath;
    int          m_notificationCount;
    QSet<QString> m_seenPaths;
    QStringList m_fileSnapshot;
    bool m_snapshotReady = false;
    bool m_readOnly = false;
    QGraphicsDropShadowEffect *m_shadow = nullptr;
    bool          m_firstScan = true;
};

// ───────────────────────────────────────────── NotificationCard

class NotificationCard : public QFrame {
public:
    NotificationCard(StatusPanel *panel, const NotificationInfo &info, QWidget *parent=nullptr);
    void setReadOnly(bool enabled);

protected:
    void mousePressEvent(QMouseEvent *e) override;

private:
    StatusPanel      *m_panel;
    NotificationInfo  m_info;
    QLabel           *m_titleLabel;
    QPushButton      *m_closeButton = nullptr;
};

// ───────────────────────────────────────────── NotificationBadge
// Small always-on-top stub + numbered circle. Only shows count.

class NotificationBadge : public QWidget {
public:
    explicit NotificationBadge(OverlayRoot *overlay, QWidget *parent=nullptr);

    void setCount(int c);
    void syncScreenGeometry(const QRect &screen);

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;   // body defined later

private:
    OverlayRoot *m_overlay;
    int          m_count;
    bool         m_touchDown = false;
    QTimer      *m_raiseTimer = nullptr;
};

// ───────────────────────────────────────────── StatusPanel impl

StatusPanel::StatusPanel(QWidget *parent)
    : QWidget(parent),
      m_inner(nullptr),
      m_content(nullptr),
      m_list(nullptr),
      m_width(0),
      m_maxH(0),
      m_dirPath(),
      m_notificationCount(0)
{
    setWindowFlag(Qt::WindowDoesNotAcceptFocus,true);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_TranslucentBackground);

    QRect g = alternixActiveScreenGeometry();

    m_width = qMin(520, int(g.width()*0.65));
    m_maxH  = int(g.height()*0.9);

    int top = int(g.height()*0.20);
    // right side mirror of osm-running
    setGeometry(g.width() - m_width, top, m_width, 200);

    QVBoxLayout *outer = new QVBoxLayout(this);
    // mirror margins: osm-running uses (0,20,20,20); we use (20,20,0,20)
    outer->setContentsMargins(20, 20, 0, 20);

    m_inner = new QWidget(this);
    m_inner->setObjectName("inner");
    m_inner->setStyleSheet(
        "#inner{"
        " background:#80708099;"
        " border-top-left-radius:26px;"
        " border-bottom-left-radius:26px;"
        " border-top-right-radius:0px;"
        " border-bottom-right-radius:0px;"
        "}"
    );

    QVBoxLayout *inner = new QVBoxLayout(m_inner);
    inner->setContentsMargins(16, 16, 16, 16);

    m_content = new QWidget;
    m_content->setStyleSheet("background:#00000099; border-radius:14px;");
    m_content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

    m_list = new QVBoxLayout(m_content);
    m_list->setSpacing(16);
    // mirror of (5,5,10,15) → (10,5,5,15)
    m_list->setContentsMargins(10, 5, 5, 15);

    inner->addWidget(m_content);
    outer->addWidget(m_inner);

    // shadow (same as osm-running)
    QGraphicsDropShadowEffect *sh = new QGraphicsDropShadowEffect(this);
    sh->setBlurRadius(32);
    sh->setOffset(0, 0);
    sh->setColor(QColor(0, 0, 0, 220));
    m_inner->setGraphicsEffect(sh);
    m_shadow = sh;

    // notifications folder
    m_dirPath = QDir::homePath() + "/.osm-notify";
    QDir d(m_dirPath);
    if (!d.exists()) d.mkpath(".");

    QTimer *t = new QTimer(this);
    t->setInterval(600);
    connect(t, &QTimer::timeout, [this](){ refreshNotifications(); });
    t->start();

    refreshNotifications();
}

// Keep notification cards readable on the lockscreen, but never let a
// notification be removed, activated or dismissed until authentication.
void StatusPanel::setReadOnly(bool enabled) {
    if (m_readOnly == enabled) return;
    m_readOnly = enabled;
    if (!m_list) return;
    for (int i = 0; i < m_list->count(); ++i) {
        if (auto *card = dynamic_cast<NotificationCard*>(m_list->itemAt(i)->widget()))
            card->setReadOnly(enabled);
    }
}

// HEIGHT BASED ON ACTUAL CARD SIZEHINTS (auto height)
void StatusPanel::resizeToItems(int count) {
    Q_UNUSED(count);

    int totalH = 0;

    if (m_list) {
        // real width each card will get:
        // panel − outer(20) − inner(16+16) − list margins(10+5)
        int cardW = m_width - 20 - 32 - 15;

        int itemCount = m_list->count();
        for (int i = 0; i < itemCount; ++i) {
            QLayoutItem *it = m_list->itemAt(i);
            if (!it) continue;
            QWidget *w = it->widget();
            if (!w) continue;

            // word-wrapped labels need height-for-width, not sizeHint
            int hh = w->hasHeightForWidth() ? w->heightForWidth(cardW) : -1;
            if (hh <= 0) hh = w->sizeHint().height();
            totalH += hh;
        }

        if (itemCount > 1)
            totalH += (itemCount - 1) * m_list->spacing();

        QMargins lm = m_list->contentsMargins();
        totalH += lm.top() + lm.bottom();
    }

    // inner + outer margins overhead (approx), similar to osm-running
    int h = totalH + 72;
    QRect screenGeo = alternixActiveScreenGeometry();
    const int top = int(screenGeo.height() * 0.15);
    const int available = qMax(1, screenGeo.height() - top);
    const int maximum = qMax(1, qMin(m_maxH, available));
    h = qBound(qMin(120, maximum), h, maximum);
    m_width = qMin(m_width, screenGeo.width());

    // Panel is a child of OverlayRoot: use relative coordinates.
    setGeometry(screenGeo.width() - m_width, top, m_width, h);
}

void StatusPanel::syncScreenGeometry(const QRect &screen) {
    m_maxH = qMax(1, int(screen.height() * 0.9));
    m_width = qMin(m_width, screen.width());
    resizeToItems(m_list ? m_list->count() : 0);
}

void StatusPanel::refreshNotifications() {
    QDir dir(m_dirPath);
    dir.setNameFilters(QStringList() << "*.txt");

    QFileInfoList files = dir.entryInfoList(
        QDir::Files | QDir::Readable,
        QDir::Time | QDir::Reversed    // oldest first
    );

    // newest first
    std::reverse(files.begin(), files.end());

    // Only rebuild the widget tree when files have actually been added,
    // deleted or modified. The original 600ms loop destroyed and recreated
    // every notification card, even while the panel was closed.
    QStringList snapshot;
    snapshot.reserve(files.size());
    for (const QFileInfo &fi : files) {
        snapshot << fi.fileName() + QLatin1Char(':') +
                    QString::number(fi.size()) + QLatin1Char(':') +
                    QString::number(fi.lastModified().toMSecsSinceEpoch());
    }
    if (m_snapshotReady && snapshot == m_fileSnapshot) {
        // The original tray automatically closes whenever it is empty.
        // Keep this check even on a cache hit, otherwise an already-empty
        // visible panel can stay open indefinitely.
        if (m_notificationCount == 0 && isVisible() && onClose)
            onClose();
        return;
    }
    m_snapshotReady = true;
    m_fileSnapshot = snapshot;

    QLayoutItem *it;
    while ((it = m_list->takeAt(0))) {
        // A close-button click can trigger this refresh from inside a card's
        // own event handler. Defer destruction, as the original did.
        if (QWidget *w = it->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete it;
    }

    QStringList titles;
    QSet<QString> newSeen;
    int count = 0;

    for (const QFileInfo &fi : files) {
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
            continue;

        QTextStream in(&f);
        QString contents = in.readAll();

        QStringList lines = contents.split('\n');
        for (QString &ln : lines)
            ln = ln.trimmed();

        QString rawTitle;
        QString body;
        QString soundLine;

        int firstNonEmpty = -1;
        for (int i = 0; i < lines.size(); ++i) {
            if (!lines[i].isEmpty()) {
                firstNonEmpty = i;
                break;
            }
        }

        if (firstNonEmpty >= 0) {
            rawTitle = lines[firstNonEmpty];
            QStringList rest;
            for (int i = firstNonEmpty + 1; i < lines.size(); ++i) {
                // optional "sound:" control line – not shown in the body
                if (lines[i].startsWith("sound:", Qt::CaseInsensitive)) {
                    soundLine = lines[i].mid(6).trimmed();
                    continue;
                }
                rest << lines[i];
            }
            body = rest.join('\n').trimmed();
        } else {
            rawTitle.clear();
            body.clear();
        }

        QString title = rawTitle;
        if (title.isEmpty()) {
            QString base = fi.completeBaseName();
            if (!base.isEmpty())
                title = base;
            else
                title = "(REDACTED)";
            body = contents.trimmed();
        }

        NotificationInfo info;
        info.title = title;
        info.body  = body;
        info.path  = fi.absoluteFilePath();
        info.sound = soundLine;
        info.when  = fi.lastModified();

        titles << title;

        // sound for newly-appeared notifications (skip initial scan)
        newSeen.insert(info.path);
        if (!m_seenPaths.contains(info.path) && !m_firstScan) {
            bool alarmish = title.startsWith("⏰");
            playNotificationSound(info.sound, alarmish);
        }

        NotificationCard *card = new NotificationCard(this, info, m_content);
        card->setReadOnly(m_readOnly);
        m_list->addWidget(card);
        count++;
    }

    m_seenPaths = newSeen;
    m_firstScan = false;

    m_notificationCount = count;

    // compute and apply width (same logic as osm-running)
    int needed = computeRequiredWidth(titles);
    QRect scr = alternixActiveScreenGeometry();
    m_width = qMin(qMin(needed, 1080), scr.width());

    QRect g = geometry();
    int x = alternixActiveScreenGeometry().width() - m_width;
    if (g.width() != m_width || g.x() != x)
        setGeometry(x, g.y(), m_width, g.height());

    resizeToItems(count);

    if (onCountChanged)
        onCountChanged(m_notificationCount);

    // Preserve auto-close when the notification list becomes empty. The
    // callback distinguishes an intentionally opened empty tray (briefly
    // displayed) from deleting the final notification (close immediately).
    if (count == 0 && isVisible() && onClose)
        onClose();
}

void StatusPanel::removeNotification(const QString &path) {
    // The check in the action handler is repeated here so even a queued
    // click cannot dismiss notifications after the screen becomes locked.
    if (m_readOnly || statusSessionLocked()) return;
    if (!QFile::remove(path) && QFileInfo::exists(path)) {
        qWarning() << "osm-status: could not dismiss notification:" << path;
        return;
    }

    // Force a disk rescan even if filesystem metadata matches the old snapshot.
    m_snapshotReady = false;
    refreshNotifications();
}

// ───────────────────────────────────────────── NotificationCard impl

NotificationCard::NotificationCard(
    StatusPanel *panel,
    const NotificationInfo &info,
    QWidget *parent)
    : QFrame(parent), m_panel(panel), m_info(info)
{
    // auto height: let layout decide; just a small minimum
    setMinimumHeight(60);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

    setStyleSheet("background:#282828;border-radius:14px;border:none;");

    QHBoxLayout *h = new QHBoxLayout(this);
    h->setContentsMargins(10, 5, 10, 5);
    h->setSpacing(10);

    // TIME LABEL (left side)
    QLabel *timeLbl = new QLabel(
        m_info.when.toLocalTime().toString("hh:mm"),
        this
    );
    timeLbl->setFixedWidth(64);
    // Center time vertically & horizontally in its column
    timeLbl->setAlignment(Qt::AlignCenter);
    timeLbl->setStyleSheet("color:#BBBBBB;font-size:20px;");

    // TITLE + BODY stacked vertically
    QWidget *textBox = new QWidget(this);
    QVBoxLayout *v = new QVBoxLayout(textBox);
    v->setContentsMargins(10,10,10,25);
    v->setSpacing(10);

    QLabel *title = new QLabel(m_info.title, this);
    title->setStyleSheet("color:white;font-size:28px;font-weight:bold;");
    title->setWordWrap(true);
    title->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_titleLabel = title;
    v->addWidget(title);

    // BODY (2nd line, optional)
    if (!m_info.body.isEmpty()) {
        QLabel *body = new QLabel(m_info.body, this);
        body->setStyleSheet("color:#CCCCCC;font-size:22px;");
        body->setWordWrap(true);
        body->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        v->addWidget(body);
    }

    // CLOSE BUTTON — match osm-running exactly
    QPushButton *close = new QPushButton("❌", this);
    close->setFixedSize(48, 48);
    close->setStyleSheet(
        "QPushButton{color:#ff4a6a;background:#00000099;border:none;"
        "border-radius:14px;font-size:26px;}"
        "QPushButton:hover { color:#ff1616; background:#ad1236; border-radius:18px; }"
        "QPushButton:pressed { color:#ffffff; background:#550000; border-radius:18px; }"
    );

    m_closeButton = close;
    close->setFocusPolicy(Qt::NoFocus);
    // Keep close-button mouse events local to this control rather than
    // allowing them to bubble to the full-screen overlay parent.
    close->setAttribute(Qt::WA_NoMousePropagation, true);

    // Build layout.
    h->addWidget(timeLbl);
    h->addWidget(textBox, 1);
    h->addWidget(close);

    // Defer rebuilding the notification list until the button's clicked
    // event has completed. The refresh destroys/recreates card widgets.
    connect(close, &QPushButton::clicked, close, [this]() {
        if (!m_panel || m_panel->readOnly() || statusSessionLocked())
            return;

        QPointer<StatusPanel> panel(m_panel);
        const QString notificationPath = m_info.path;
        QTimer::singleShot(0, panel, [panel, notificationPath]() {
            if (panel)
                panel->removeNotification(notificationPath);
        });
    });
}

void NotificationCard::setReadOnly(bool enabled) {
    if (m_closeButton) {
        m_closeButton->setEnabled(!enabled);
        m_closeButton->setToolTip(enabled ? "Unlock to dismiss this notification"
                                           : QString());
    }
}

void NotificationCard::mousePressEvent(QMouseEvent *e) {
    if (m_panel && (m_panel->readOnly() || statusSessionLocked())) {
        e->accept(); // read-only: never dispatch entry activation while locked
        return;
    }
    if(e->button()==Qt::LeftButton) {
        // could later add “tap to open file” etc; for now do nothing
    }
    QFrame::mousePressEvent(e);
}

// ───────────────────────────────────────────── NotificationBadge impl
// (methods that don't need OverlayRoot's full definition)

NotificationBadge::NotificationBadge(OverlayRoot *overlay, QWidget *parent)
    : QWidget(nullptr),        // force top-level window
      m_overlay(overlay),
      m_count(0)
{
    Q_UNUSED(parent);

    setWindowFlags(Qt::FramelessWindowHint
                   | Qt::WindowStaysOnTopHint
                   | Qt::BypassWindowManagerHint
                   | Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_AcceptTouchEvents, true);

    syncScreenGeometry(alternixActiveScreenGeometry());

    hide();

    // Keep the visible handle above ordinary windows and other top-level overlays.
    m_raiseTimer = new QTimer(this);
    m_raiseTimer->setInterval(250);
    connect(m_raiseTimer, &QTimer::timeout, this, [this]() {
        if (isVisible()) raise();
    });
    m_raiseTimer->start();
}

void NotificationBadge::syncScreenGeometry(const QRect &g) {
    if (!g.isValid() || g.isEmpty()) return;
    const int stubWidth = 22;
    const QRect target(g.x() + g.width() - stubWidth - 4,
                       g.y() + int(g.height() * 0.15),
                       stubWidth + 8, 54 + 32);
    if (geometry() != target) setGeometry(target);
}

void NotificationBadge::setCount(int c) {
    c = qMax(0, c);
    if (c == m_count && isVisible() == (c > 0)) return;
    const bool countChanged = c != m_count;
    m_count = c;
    if (m_count <= 0) {
        if (isVisible()) hide();
    } else if (!isVisible()) {
        show();
        raise(); // only on a hidden -> visible transition
    }
    if (countChanged && isVisible()) update();
}

void NotificationBadge::paintEvent(QPaintEvent *e) {
    Q_UNUSED(e);
    if (m_count <= 0)
        return;

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    int stubWidth  = 24;
    int stubHeight = 54;

    int marginTop = 24;
    int x = width() - stubWidth - 4;
    int y = marginTop;

    // stub: same translucent colour as main overlay (#80708099)
    // ARGB = (0x80, 0x70, 0x80, 0x99) → (128, 112, 128, 153)
    QRectF stubRect(x, y, stubWidth, stubHeight);
    p.setBrush(QColor(112, 128, 153, 128));
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(stubRect, 6, 6);

    // blue circle with count – anchored to TOP LEFT of the stub
    int radius = 14;
    QPointF circleCenter(x + radius, y); // top edge aligned, left aligned
    p.setBrush(QColor(0, 160, 220));
    p.setPen(Qt::NoPen);
    p.drawEllipse(circleCenter, radius, radius);

    // notification count text
    p.setPen(Qt::white);
    QFont f = font();
    f.setBold(true);
    f.setPointSize(16);
    p.setFont(f);

    QRectF textRect(circleCenter.x() - radius,
                    circleCenter.y() - radius,
                    radius * 2,
                    radius * 2);
    p.drawText(textRect, Qt::AlignCenter, QString::number(m_count));
}

// ───────────────────────────────────────────── OverlayRoot

class OverlayRoot : public QWidget {
public:
    explicit OverlayRoot()
        : m_panel(nullptr), m_badge(nullptr), m_panelVisible(false),
          m_statusOverlayLock(statusOverlayMarkerPath(QStringLiteral("osm-status")))
    {
        m_statusOverlayLock.setStaleLockTime(0);
        setWindowFlags(Qt::FramelessWindowHint |
                       Qt::Tool |
                       Qt::WindowStaysOnTopHint |
                       Qt::X11BypassWindowManagerHint |
                       Qt::WindowDoesNotAcceptFocus);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_DeleteOnClose);

        m_screenGeo = alternixActiveScreenGeometry();
        setGeometry(m_screenGeo);
        m_panel = new StatusPanel(this);
        m_shadow = m_panel->shadow();
        m_panel->move(m_screenGeo.width(), m_panel->y());
        m_panel->hide();
        // Empty trays must still respond to a swipe, as in the original.
        // Only a tray that was opened empty gets a short grace period before
        // automatically closing; deleting the last notification closes now.
        m_panel->setCloseCallback([this]() {
            if (m_panelVisible && !m_openedEmpty) hidePanel();
        });

        m_badge = new NotificationBadge(this);
        m_panel->onCountChanged = [this](int n) {
            if (n > 0) m_openedEmpty = false;
            if (m_badge) m_badge->setCount(m_panelVisible ? 0 : n);
        };
        // StatusPanel's initial scan happened before onCountChanged was set.
        m_badge->setCount(m_panel->notificationCount());
        hide();

        // The panel is a child of this full-screen transparent window. Re-raise
        // the root while open so the popout remains above lockscreen/desktop
        // windows that periodically restack themselves.
        m_raiseTimer = new QTimer(this);
        m_raiseTimer->setInterval(100);
        connect(m_raiseTimer, &QTimer::timeout, this, [this]() {
            if (!m_panelVisible) return;
            raise();
            if (m_panel) m_panel->raise();
        });
        m_raiseTimer->start();
    }

    void syncScreenGeometry(const QRect &g) {
        if (!g.isValid() || g.isEmpty()) return;
        if (m_screenGeo == g && geometry() == g) return;
        m_screenGeo = g;
        setGeometry(g);
        if (m_panel) {
            m_panel->syncScreenGeometry(g);
            if (!m_animation || m_animation->state() != QAbstractAnimation::Running)
                m_panel->move(m_panelVisible ? g.width() - m_panel->width() : g.width(),
                              m_panel->y());
        }
        if (m_badge) m_badge->syncScreenGeometry(g);
    }

    // Place the activation handle alongside the notification panel rather
    // than stretching it over the full screen height. StatusPanel is a child
    // of this root, so its y/height are root-local; convert y to screen space
    // while keeping the handle flush with the active screen's right edge.
    // The activation edge is a separate always-on-top window. It must not
    // remain over the notification panel while the panel is open, otherwise
    // its transparent 25px strip intercepts clicks on controls near the
    // panel's right edge (including every notification's red X button).
    bool panelVisible() const { return m_panelVisible; }

    QRect activationHandleGeometry(const QRect &screen) const {
        const int width = qMin(25, screen.width());
        const int top = m_panel ? m_panel->y() : int(screen.height() * 0.15);
        const int height = m_panel ? m_panel->height()
                                   : qMax(1, int(screen.height() * 0.9));
        return QRect(screen.x() + screen.width() - width,
                     screen.y() + top,
                     width,
                     qMax(1, height));
    }

    void showPanel() {
        logStatusActivation(QStringLiteral("showPanel requested; visible=%1; locked=%2; powerMarker=%3")
            .arg(m_panelVisible).arg(statusSessionLocked())
            .arg(statusOverlayMarkerActive(QStringLiteral("osm-power"))));
        if (m_panelVisible || !m_panel) {
            logStatusActivation(QStringLiteral("showPanel ignored: already visible or panel missing"));
            return;
        }
        // The lockscreen must explicitly yield only to this read-only popup;
        // the marker is acquired before the popup is raised. The lockscreen
        // continues to own the keyboard grab and never releases authentication.
        const bool locked = statusSessionLocked();
        if (locked && !m_statusOverlayLock.isLocked() &&
            !m_statusOverlayLock.tryLock(0)) {
            // Keep the popup read-only even if the lockscreen marker cannot
            // be acquired; the lockscreen retains its keyboard grab.
            logStatusActivation(QStringLiteral("lockscreen yield marker unavailable; showing read-only popup anyway"));
        }
        m_panel->setReadOnly(locked);
        syncScreenGeometry(alternixActiveScreenGeometry());
        // Refresh first so newly created notifications are shown at once.
        // Unlike V4, NEVER reject opening just because the tray is empty.
        // The original allowed the swipe to open it and then auto-closed it.
        m_panel->refreshNotifications();
        m_openedEmpty = m_panel->notificationCount() == 0;

        const bool reversing = m_animation &&
                               m_animation->state() == QAbstractAnimation::Running;
        if (m_animation) { m_animation->stop(); m_animation->deleteLater(); m_animation = nullptr; }
        m_panelVisible = true;
        if (!isVisible()) show();
        raise();
        if (m_panel) m_panel->raise();
        logStatusActivation(QStringLiteral("showPanel opened; readOnly=%1").arg(locked));
        if (locked) {
            // The lockscreen can run one more enforcement tick before it
            // notices the popup marker. One delayed raise handles that race,
            // rather than introducing a constant X11 restacking loop.
            QTimer::singleShot(180, this, [this]() {
                if (m_panelVisible && statusSessionLocked() &&
                    m_statusOverlayLock.isLocked()) raise();
            });
        }
        const QRect end(m_screenGeo.width() - m_panel->width(), m_panel->y(),
                        m_panel->width(), m_panel->height());
        QRect start = m_panel->geometry();
        if (!reversing) start.moveLeft(m_screenGeo.width());
        m_panel->setGeometry(start);
        if (m_shadow) m_shadow->setEnabled(false);
        m_panel->show();
        if (m_badge) m_badge->setCount(0);

        auto *anim = new QPropertyAnimation(m_panel, "geometry", this);
        m_animation = anim;
        anim->setDuration(180);
        anim->setStartValue(start);
        anim->setEndValue(end);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim, &QPropertyAnimation::finished, this, [this, anim]() {
            if (m_animation != anim || !m_panelVisible) return;
            m_animation = nullptr;
            if (m_shadow) m_shadow->setEnabled(true);
        });
        anim->start(QAbstractAnimation::DeleteWhenStopped);

        // Keep an intentionally opened empty tray visible, matching the
        // known-working legacy behaviour. It closes when dismissed or when
        // the notification list becomes empty after containing items.
    }

    void checkSessionSecurity() {
        if (!m_panel) return;
        const bool locked = statusSessionLocked();
        // osm-status is intentionally the topmost notification surface. Do not
        // silently cancel its activation merely because osm-power is running.
        m_panel->setReadOnly(locked);
        if (m_panelVisible && locked) {
            if (!m_statusOverlayLock.isLocked() && !m_statusOverlayLock.tryLock(0)) {
                logStatusActivation(QStringLiteral("security poll: lockscreen yield marker unavailable; retaining read-only popup"));
            }
            raise();
            if (m_panel) m_panel->raise();
        } else if (!locked && m_statusOverlayLock.isLocked()) {
            m_statusOverlayLock.unlock();
        }
        // On unlock the regular badge may be under the old lockscreen.
        if (m_lastLocked && !locked && !m_panelVisible && m_badge &&
            m_panel->notificationCount() > 0)
            m_badge->raise();
        m_lastLocked = locked;
    }

    void hidePanel() {
        if (!m_panelVisible || !m_panel) return;
        logStatusActivation(QStringLiteral("hidePanel requested"));
        m_panelVisible = false;
        m_openedEmpty = false;
        if (m_animation) { m_animation->stop(); m_animation->deleteLater(); m_animation = nullptr; }
        if (m_shadow) m_shadow->setEnabled(false);
        const QRect start = m_panel->geometry();
        QRect end = start;
        end.moveLeft(m_screenGeo.width());

        auto *anim = new QPropertyAnimation(m_panel, "geometry", this);
        m_animation = anim;
        anim->setDuration(170);
        anim->setStartValue(start);
        anim->setEndValue(end);
        anim->setEasingCurve(QEasingCurve::InCubic);
        connect(anim, &QPropertyAnimation::finished, this, [this, anim]() {
            if (m_animation != anim || m_panelVisible) return;
            m_animation = nullptr;
            m_panel->hide();
            if (m_statusOverlayLock.isLocked()) {
                // Allow the lockscreen's 120 ms enforcement timer to reclaim
                // its mouse grab BEFORE the full-screen input shield goes away.
                m_statusOverlayLock.unlock();
                QTimer::singleShot(200, this, [this]() {
                    if (!m_panelVisible) hide();
                });
            } else {
                hide();
            }
            if (m_badge) m_badge->setCount(m_panel->notificationCount());
        });
        anim->start(QAbstractAnimation::DeleteWhenStopped);
    }

protected:
    void mousePressEvent(QMouseEvent *e) override {
        if (m_panel && !m_panel->geometry().contains(e->pos())) hidePanel();
        else QWidget::mousePressEvent(e);
    }

private:
    StatusPanel *m_panel;
    NotificationBadge *m_badge;
    bool m_panelVisible;
    bool m_openedEmpty = false;
    bool m_lastLocked = false;
    QLockFile m_statusOverlayLock;
    QRect m_screenGeo;
    QPointer<QPropertyAnimation> m_animation;
    QGraphicsDropShadowEffect *m_shadow = nullptr;
    QTimer *m_raiseTimer = nullptr;
    friend class NotificationBadge;
};

// ───────────────────────────────────────────── NotificationBadge::mousePressEvent
// (now after OverlayRoot is fully defined)

bool NotificationBadge::event(QEvent *event) {
    if (event->type() == QEvent::TouchBegin) {
        m_touchDown = true;
        event->accept();
        return true;
    }
    if (event->type() == QEvent::TouchEnd) {
        const bool wasTap = m_touchDown;
        m_touchDown = false;
        event->accept();
        if (wasTap && m_overlay) {
            logStatusActivation(QStringLiteral("badge touchscreen tap"));
            m_overlay->showPanel();
        }
        return true;
    }
    if (event->type() == QEvent::TouchCancel) {
        m_touchDown = false;
        event->accept();
        return true;
    }
    return QWidget::event(event);
}

void NotificationBadge::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton && m_overlay) {
        e->accept();
        logStatusActivation(QStringLiteral("badge mouse click"));
        m_overlay->showPanel();
        return;
    }
    QWidget::mousePressEvent(e);
}

// ───────────────────────────────────────────── ActivationEdgeBar
// Always-on-top, right-side touch bar (mirror of osm-running's left bar)

class ActivationEdgeBar : public QWidget {
public:
    explicit ActivationEdgeBar(OverlayRoot *overlay, QWidget *parent = nullptr)
        : QWidget(parent),
          m_overlay(overlay),
          m_dragging(false)
    {
        setWindowFlags(Qt::FramelessWindowHint
                       | Qt::WindowStaysOnTopHint
                       | Qt::BypassWindowManagerHint
                       | Qt::WindowDoesNotAcceptFocus);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setMouseTracking(true);
        setAttribute(Qt::WA_AcceptTouchEvents, true);

        QRect g = alternixActiveScreenGeometry();
        syncScreenGeometry(g);
        setStyleSheet("background: rgba(0,0,0,0);");

        show();
        raise();

        // Keep the activation edge above the desktop only while the panel is
        // closed. It is a separate top-level window and otherwise sits over
        // the panel's rightmost pixels, stealing mouse/touch input from the
        // close buttons. Hide it as soon as the pop-out opens; restore it when
        // the pop-out closes.
        m_raiseTimer = new QTimer(this);
        m_raiseTimer->setInterval(20);
        connect(m_raiseTimer, &QTimer::timeout, this, [this]() {
            syncScreenGeometry(alternixActiveScreenGeometry());
            if (m_overlay && m_overlay->panelVisible()) {
                if (isVisible()) hide();
                return;
            }
            if (!isVisible()) show();
            raise();
        });
        m_raiseTimer->start();
    }

    void syncScreenGeometry(const QRect &g) {
        if (!g.isValid() || g.isEmpty()) return;
        const QRect target = m_overlay
            ? m_overlay->activationHandleGeometry(g)
            : QRect(g.x() + g.width() - qMin(25, g.width()),
                    g.y() + int(g.height() * 0.15),
                    qMin(25, g.width()),
                    qMax(1, int(g.height() * 0.9)));
        if (geometry() != target) setGeometry(target);
    }

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::TouchBegin ||
            event->type() == QEvent::TouchUpdate ||
            event->type() == QEvent::TouchEnd ||
            event->type() == QEvent::TouchCancel) {
            auto *touch = static_cast<QTouchEvent *>(event);
            if (event->type() == QEvent::TouchBegin) {
                if (!touch->touchPoints().isEmpty()) {
                    m_pressPos = touch->touchPoints().first().screenPos().toPoint();
                    m_dragging = true;
                }
            } else if (event->type() == QEvent::TouchUpdate && m_dragging &&
                       !touch->touchPoints().isEmpty()) {
                if (m_pressPos.x() - touch->touchPoints().first().screenPos().x() > 12) {
                    logStatusActivation(QStringLiteral("edge touchscreen swipe left"));
                    if (m_overlay) m_overlay->showPanel();
                    m_dragging = false;
                }
            } else if (event->type() == QEvent::TouchEnd) {
                const bool wasTap = m_dragging;
                m_dragging = false;
                if (wasTap && m_overlay) {
                    logStatusActivation(QStringLiteral("edge touchscreen tap"));
                    m_overlay->showPanel();
                }
            } else if (event->type() == QEvent::TouchCancel) {
                m_dragging = false;
            }
            event->accept();
            return true;
        }
        return QWidget::event(event);
    }

    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton) {
            m_dragging = true;
            m_pressPos = e->globalPos();
            raise();
            logStatusActivation(QStringLiteral("edge mouse press at %1,%2")
                .arg(m_pressPos.x()).arg(m_pressPos.y()));

            // QWidget's default mousePressEvent() ignores ordinary left
            // clicks. On X11 that can let the press propagate to the window
            // underneath, so this edge widget never receives the drag.
            // Accept and grab explicitly to keep the complete gesture.
            e->accept();
            grabMouse();
            return;
        }
        QWidget::mousePressEvent(e);
    }

    void mouseMoveEvent(QMouseEvent *e) override {
        if (!m_dragging) {
            QWidget::mouseMoveEvent(e);
            return;
        }

        // Swipe left from the right edge. The mouse grab keeps motion
        // events arriving even after the pointer leaves this narrow bar.
        const int dx = m_pressPos.x() - e->globalPos().x();
        if (dx > 12) {
            m_dragging = false;
            releaseMouse();
            logStatusActivation(QStringLiteral("edge mouse swipe left"));
            if (m_overlay)
                m_overlay->showPanel();
            e->accept();
            return;
        }

        e->accept();
    }

    void mouseReleaseEvent(QMouseEvent *e) override {
        const bool wasTap = m_dragging;
        m_dragging = false;
        if (QWidget::mouseGrabber() == this)
            releaseMouse();
        if (e->button() == Qt::LeftButton && wasTap && m_overlay) {
            logStatusActivation(QStringLiteral("edge mouse tap"));
            m_overlay->showPanel();
        }
        e->accept();
    }

    void paintEvent(QPaintEvent *) override {
        // fully invisible
    }

private:
    OverlayRoot *m_overlay;
    bool         m_dragging;
    QPoint       m_pressPos;
    QTimer      *m_raiseTimer = nullptr;
};

// ───────────────────────────────────────────── Notification helpers

static QString stripMarkup(QString s) {
    // The fdo spec allows a small HTML subset in the body – flatten it.
    s.replace(QRegularExpression("<br\\s*/?>", QRegularExpression::CaseInsensitiveOption), "\n");
    s.remove(QRegularExpression("<[^>]*>"));
    s.replace("&lt;", "<").replace("&gt;", ">")
     .replace("&quot;", "\"").replace("&apos;", "'")
     .replace("&amp;", "&");
    return s.trimmed();
}

static QString notifyDirPath() {
    return QDir::homePath() + "/.osm-notify";
}

// Write one notification file. Returns the file path (empty on failure).
// File format matches what StatusPanel::refreshNotifications() expects:
//   first non-empty line = title, rest = body.
static QString writeNotificationFile(const QString &title,
                                     const QString &body,
                                     quint32 id,
                                     const QString &sound = QString())
{
    QDir d(notifyDirPath());
    if (!d.exists()) d.mkpath(".");

    // sortable, unique name: epoch-ms + dbus id
    QString name = QString("%1-%2.txt")
        .arg(QDateTime::currentMSecsSinceEpoch())
        .arg(id);

    QFile f(d.absoluteFilePath(name));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
        return QString();

    QTextStream out(&f);
    QString t = title.trimmed();
    if (t.isEmpty()) t = "Notification";
    // keep title single-line so the panel parser stays happy
    t.replace('\n', ' ');
    out << t << "\n";
    QString b = body.trimmed();
    if (!b.isEmpty())
        out << b << "\n";
    if (!sound.trimmed().isEmpty())
        out << "sound:" << sound.trimmed() << "\n";
    f.close();
    return f.fileName();
}

// ───────────────────────────────────────────── NotificationServer
// Implements org.freedesktop.Notifications so ordinary apps
// (Firefox, mail, chat, notify-send, …) land in ~/.osm-notify
// and therefore in the StatusPanel.

// Implemented as a QDBusVirtualObject (raw message handling) instead of a
// Q_OBJECT slots class, so NO moc step is needed — plain g++ build.

class NotificationServer : public QDBusVirtualObject {
public:
    explicit NotificationServer(OverlayRoot *overlay, QObject *parent = nullptr)
        : QDBusVirtualObject(parent), m_overlay(overlay), m_nextId(1) {}

    bool registerOnBus() {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            qWarning() << "osm-status: no D-Bus session bus – app notifications disabled";
            return false;
        }
        if (!bus.registerService("org.freedesktop.Notifications")) {
            qWarning() << "osm-status: org.freedesktop.Notifications already owned"
                       << "(another notification daemon running?)";
            return false;
        }
        return bus.registerVirtualObject("/org/freedesktop/Notifications", this);
    }

    // ---- QDBusVirtualObject interface -------------------------------

    QString introspect(const QString &path) const override {
        Q_UNUSED(path);
        return QStringLiteral(
            "<interface name=\"org.freedesktop.Notifications\">"
            " <method name=\"Notify\">"
            "  <arg direction=\"in\"  type=\"s\"/>"
            "  <arg direction=\"in\"  type=\"u\"/>"
            "  <arg direction=\"in\"  type=\"s\"/>"
            "  <arg direction=\"in\"  type=\"s\"/>"
            "  <arg direction=\"in\"  type=\"s\"/>"
            "  <arg direction=\"in\"  type=\"as\"/>"
            "  <arg direction=\"in\"  type=\"a{sv}\"/>"
            "  <arg direction=\"in\"  type=\"i\"/>"
            "  <arg direction=\"out\" type=\"u\"/>"
            " </method>"
            " <method name=\"CloseNotification\">"
            "  <arg direction=\"in\" type=\"u\"/>"
            " </method>"
            " <method name=\"GetCapabilities\">"
            "  <arg direction=\"out\" type=\"as\"/>"
            " </method>"
            " <method name=\"GetServerInformation\">"
            "  <arg direction=\"out\" type=\"s\"/>"
            "  <arg direction=\"out\" type=\"s\"/>"
            "  <arg direction=\"out\" type=\"s\"/>"
            "  <arg direction=\"out\" type=\"s\"/>"
            " </method>"
            " <signal name=\"NotificationClosed\">"
            "  <arg type=\"u\"/><arg type=\"u\"/>"
            " </signal>"
            " <signal name=\"ActionInvoked\">"
            "  <arg type=\"u\"/><arg type=\"s\"/>"
            " </signal>"
            "</interface>");
    }

    bool handleMessage(const QDBusMessage &msg,
                       const QDBusConnection &connection) override
    {
        const QString member = msg.member();

        if (member == "Notify") {
            const QList<QVariant> a = msg.arguments();
            if (a.size() < 8) return false;

            QString     app_name    = a.at(0).toString();
            uint        replaces_id = a.at(1).toUInt();
            QString     summary     = a.at(3).toString();
            QString     body        = a.at(4).toString();

            // hints arrive as a marshalled a{sv}
            QVariantMap hints;
            if (a.at(6).canConvert<QDBusArgument>())
                hints = qdbus_cast<QVariantMap>(
                    a.at(6).value<QDBusArgument>());
            else
                hints = a.at(6).toMap();

            uint id = doNotify(app_name, replaces_id, summary, body, hints);
            QDBusConnection(connection).send(msg.createReply(QVariant(id)));
            return true;
        }

        if (member == "CloseNotification") {
            uint id = msg.arguments().value(0).toUInt();
            if (m_files.contains(id))
                QFile::remove(m_files.take(id));

            QDBusConnection bus(connection);
            bus.send(msg.createReply());

            QDBusMessage sig = QDBusMessage::createSignal(
                "/org/freedesktop/Notifications",
                "org.freedesktop.Notifications",
                "NotificationClosed");
            sig << id << uint(3) /* closed by call */;
            bus.send(sig);
            return true;
        }

        if (member == "GetCapabilities") {
            QDBusConnection(connection).send(msg.createReply(
                QVariant(QStringList()
                         << "body" << "body-markup" << "persistence")));
            return true;
        }

        if (member == "GetServerInformation") {
            QDBusConnection(connection).send(msg.createReply(
                QVariantList() << "osm-status"      // name
                               << "AlterniTech"     // vendor
                               << "1.0"             // version
                               << "1.2"));          // spec version
            return true;
        }

        return false;   // unknown member → let Qt reply with an error
    }

private:
    uint doNotify(const QString &app_name,
                  uint replaces_id,
                  const QString &summary,
                  const QString &body,
                  const QVariantMap &hints)
    {
        uint id = replaces_id != 0 ? replaces_id : m_nextId++;

        // Replacing an existing notification? Drop the old file first.
        if (replaces_id != 0 && m_files.contains(replaces_id))
            QFile::remove(m_files.take(replaces_id));

        QString title = summary.trimmed();
        if (title.isEmpty()) title = app_name.trimmed();

        QString cleanBody = stripMarkup(body);

        // Prefix the app name when it adds information
        if (!app_name.trimmed().isEmpty() &&
            app_name.trimmed().compare(title, Qt::CaseInsensitive) != 0)
        {
            cleanBody = cleanBody.isEmpty()
                ? QString("(%1)").arg(app_name.trimmed())
                : QString("%1\n(%2)").arg(cleanBody, app_name.trimmed());
        }

        QString path = writeNotificationFile(title, cleanBody, id);
        if (!path.isEmpty())
            m_files.insert(id, path);

        // urgency: 0 low, 1 normal, 2 critical.  Alarms/critical pop the panel.
        int urgency = 1;
        if (hints.contains("urgency"))
            urgency = hints.value("urgency").toInt();
        QString category = hints.value("category").toString();

        bool isAlarm = category.startsWith("alarm") || urgency >= 2;
        if (isAlarm && m_overlay)
            m_overlay->showPanel();

        return id;
    }

    OverlayRoot        *m_overlay;
    uint                m_nextId;
    QMap<uint, QString> m_files;
};

// ───────────────────────────────────────────── AlarmWatcher
// Reads ~/.osm-alarms, one alarm per line:
//   HH:MM|Title|Body                  → one-shot today (removed after firing)
//   yyyy-MM-dd HH:MM|Title|Body       → one-shot at date (removed after firing)
//   daily HH:MM|Title|Body            → repeats every day
// An optional 4th field is a per-alarm sound file:
//   HH:MM|Title|Body|/path/to/sound.wav
// Fires as a critical notification, so the panel slides out.

class AlarmWatcher : public QObject {
public:
    explicit AlarmWatcher(OverlayRoot *overlay, QObject *parent = nullptr)
        : QObject(parent), m_overlay(overlay)
    {
        m_path = QDir::homePath() + "/.osm-alarms";

        // ensure the file exists so users can just edit it
        if (!QFile::exists(m_path)) {
            QFile f(m_path);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&f);
                out << "# osm-status alarms\n"
                       "# HH:MM|Title|Body            one-shot today\n"
                       "# yyyy-MM-dd HH:MM|Title|Body one-shot on date\n"
                       "# daily HH:MM|Title|Body      repeats every day\n";
            }
        }

        QTimer *t = new QTimer(this);
        t->setInterval(15 * 1000);   // check ~4× per minute
        connect(t, &QTimer::timeout, [this]() { check(); });
        t->start();
        check();
    }

private:
    void check() {
        QFile f(m_path);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
            return;

        QStringList lines = QString::fromUtf8(f.readAll()).split('\n');
        f.close();

        QDateTime now = QDateTime::currentDateTime();
        QString nowHM = now.toString("HH:mm");
        QString today = now.date().toString("yyyy-MM-dd");

        bool changed = false;
        QStringList keep;

        for (const QString &raw : lines) {
            QString line = raw.trimmed();
            if (line.isEmpty() || line.startsWith('#')) {
                keep << raw;
                continue;
            }

            QStringList parts = line.split('|');
            QString when = parts.value(0).trimmed();
            QString title = parts.value(1, "Alarm").trimmed();
            QString body  = parts.value(2).trimmed();
            QString sound = parts.value(3).trimmed();   // optional per-alarm sound file
            if (title.isEmpty()) title = "Alarm";

            bool fire = false;
            bool oneShot = true;

            if (when.startsWith("daily ", Qt::CaseInsensitive)) {
                oneShot = false;
                fire = (when.mid(6).trimmed() == nowHM);
            } else if (when.contains(' ')) {
                // dated: yyyy-MM-dd HH:mm  – also fire if overdue (missed while off)
                QDateTime dt = QDateTime::fromString(when, "yyyy-MM-dd HH:mm");
                fire = dt.isValid() && dt <= now;
            } else {
                fire = (when == nowHM);
            }

            // debounce: don't refire the same daily alarm within the same minute
            QString fireKey = when + "|" + title + "|" + today + " " + nowHM;
            if (fire && m_fired.contains(fireKey))
                fire = false;

            if (fire) {
                m_fired.insert(fireKey);
                if (m_fired.size() > 200) m_fired.clear();

                QString b = body.isEmpty()
                    ? now.toString("HH:mm")
                    : body;
                writeNotificationFile("⏰ " + title, b,
                                      QDateTime::currentMSecsSinceEpoch() % 100000,
                                      sound);
                if (m_overlay)
                    m_overlay->showPanel();

                if (oneShot) { changed = true; continue; }  // drop the line
            }

            keep << raw;
        }

        if (changed) {
            QFile w(m_path);
            if (w.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&w);
                out << keep.join('\n');
            }
        }
    }

    OverlayRoot  *m_overlay;
    QString       m_path;
    QSet<QString> m_fired;
};

// ───────────────────────────────────────────── main

int main(int argc,char**argv) {
    QApplication app(argc,argv);

    QLockFile lock(QDir::temp().absoluteFilePath("osm-status.lock"));
    lock.setStaleLockTime(0);
    if(!lock.tryLock(20))
        return 0;

    OverlayRoot root;          // overlay window
    ActivationEdgeBar bar(&root);   // always-on-top gesture edge

    auto updateScreen = [&root, &bar](const QRect &g) {
        root.syncScreenGeometry(g);
        bar.syncScreenGeometry(g);
    };
    QScreen *screen = QGuiApplication::primaryScreen();
    QObject::connect(screen, &QScreen::geometryChanged, &root,
                     [updateScreen](const QRect &) {
        updateScreen(alternixActiveScreenGeometry());
    });
    QTimer geometryPoll(&app);
    geometryPoll.setInterval(750);
    QObject::connect(&geometryPoll, &QTimer::timeout, &root, [updateScreen]() {
        updateScreen(alternixActiveScreenGeometry());
    });
    geometryPoll.start();
    updateScreen(alternixActiveScreenGeometry());

    // The lockscreen owns the global pointer grab while locked and can send a
    // lightweight, session-scoped file request from its right-edge gesture.
    // Polling one file name avoids QtNetwork or an extra resident process.
    const QString requestPath = statusOverlayMarkerPath(
        QStringLiteral("osm-status-request"));
    QTimer requestPoll(&app);
    requestPoll.setInterval(120);
    QObject::connect(&requestPoll, &QTimer::timeout, &root,
                     [&root, requestPath]() {
        if (!QFile::exists(requestPath)) return;
        // A stale request must not open an ordinary application over an
        // unlocked desktop after a crash/restart.
        QFile::remove(requestPath);
        if (statusSessionLocked()) root.showPanel();
    });
    requestPoll.start();
    QTimer securityPoll(&app);
    securityPoll.setInterval(180);
    QObject::connect(&securityPoll, &QTimer::timeout, &root,
                     [&root]() { root.checkSessionSecurity(); });
    securityPoll.start();
    root.checkSessionSecurity();

    // ensure the default sound folders exist — boot/ and notifications/
    QDir().mkpath(soundDirPath() + "/boot");
    QDir().mkpath(soundDirPath() + "/notifications");

    // ── Boot sound: played once per boot, after the first unlock ──
    // osm-lockd touches /tmp/osm_boot_unlocked on successful unlock.
    // /tmp is cleared on reboot, so the "played" marker naturally
    // resets each boot but survives re-locks, wakes, and restarts
    // of osm-status within the same boot.
    //
    // IMPORTANT: osm-lockscreen is launched at boot (systemd
    // graphical.target / SysVinit runlevel), BEFORE the X session and
    // therefore before PulseAudio has necessarily finished starting.
    // The very first unlock of the day can happen while audio isn't
    // ready yet, so a single playback attempt can silently fail. We
    // retry with backoff instead of giving up after one try, and log
    // every attempt to ~/.cache/osm-status/boot-sound.log so this is
    // diagnosable without a debugger attached.
    {
        const QString unlockedMarker = "/tmp/osm_boot_unlocked";
        const QString playedMarker   = "/tmp/osm_boot_sound_played";

        // resolves the configured/default boot sound each attempt, in
        // case the sounds folder changes between retries
        auto resolveBootFile = []() -> QString {
            QString chosen;
            {
                QSettings cfg(QDir::homePath()
                              + "/.config/Alternix/osm-settings.conf",
                              QSettings::IniFormat);
                chosen = cfg.value("Sound/BootSound").toString().trimmed();
            }
            if (!chosen.isEmpty()) {
                QString p = chosen.startsWith('/')
                    ? chosen : soundDirPath() + "/boot/" + chosen;
                if (QFile::exists(p)) return p;
            }
            return findDefaultSound("boot", "boot");
        };

        QTimer *bootPoll = new QTimer(&app);
        bootPoll->setInterval(500);
        QObject::connect(bootPoll, &QTimer::timeout,
            [bootPoll, unlockedMarker, playedMarker, resolveBootFile]() {
                if (QFile::exists(playedMarker)) {
                    bootPoll->stop();       // already done this boot
                    return;
                }
                if (!QFile::exists(unlockedMarker))
                    return;                 // still locked

                bootPoll->stop();
                logBoot("unlock detected, starting boot-sound attempts");

                // Fire onboard + ulauncher right here — same moment the
                // sound attempt sequence begins below, so they're never
                // ahead of the login sound, only alongside/after it.
                launchLoginApps();

                // retry with backoff: audio may not be up yet this
                // early in the session (see comment above)
                auto attempt = std::make_shared<int>(0);
                const int maxAttempts = 8;              // ~30s total
                static const int delaysMs[8] = {0, 1000, 2000, 3000,
                                                4000, 4000, 6000, 8000};

                // Recursive lambdas can't capture themselves by value
                // directly ([=] captures an empty std::function since
                // the variable isn't finished initializing yet) — go
                // through a shared_ptr so every copy refers to the
                // same, fully-assigned function object.
                auto tryOncePtr = std::make_shared<std::function<void()>>();
                *tryOncePtr = [=]() {
                    QString file = resolveBootFile();
                    if (file.isEmpty()) {
                        logBoot("no boot sound file found (checked "
                                "Sound/BootSound and boot.* in "
                                + soundDirPath() + "/boot) — giving up, "
                                "marking played to avoid retry loop "
                                "every boot");
                        QFile m(playedMarker);
                        if (m.open(QIODevice::WriteOnly)) m.close();
                        return;
                    }

                    QString err;
                    bool ok = playSoundFileSync(file, &err);
                    logBoot(QString("attempt %1/%2: %3 -> %4")
                            .arg(*attempt + 1).arg(maxAttempts)
                            .arg(file, ok ? "OK" : ("FAILED (" + err + ")")));

                    if (ok) {
                        QFile m(playedMarker);
                        if (m.open(QIODevice::WriteOnly)) m.close();
                        return;
                    }

                    (*attempt)++;
                    if (*attempt >= maxAttempts) {
                        logBoot("giving up after max attempts; will "
                                "retry next boot");
                        // deliberately do NOT write playedMarker, so a
                        // manual re-check is possible by relaunching
                        // osm-status within the same boot if needed
                        return;
                    }

                    logBoot(QString("scheduling retry in %1ms")
                            .arg(delaysMs[*attempt]));
                    QTimer::singleShot(delaysMs[*attempt], qApp,
                                       [tryOncePtr]() { (*tryOncePtr)(); });
                };
                (*tryOncePtr)();
            });
        bootPoll->start();

        // no lockscreen in use? stop polling quietly after 10 minutes
        QTimer::singleShot(10 * 60 * 1000, bootPoll, &QTimer::stop);
    }

    // become the desktop notification daemon (app push notifications)
    NotificationServer server(&root);
    server.registerOnBus();

    // alarms → notifications
    AlarmWatcher alarms(&root);

    return app.exec();
}


#include <QWidget>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QPaintEvent>
#include <QIcon>
#include <QColor>
#include <QMap>
#include <QWheelEvent>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QScrollArea>
#include <QScroller>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QComboBox>
#include <QSlider>
#include <QFileDialog>
#include <QColorDialog>
#include <QMessageBox>
#include <QProcess>
#include <QSettings>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPixmap>
#include <QPainter>
#include <QTimer>
#include <QElapsedTimer>
#include <QTemporaryFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScreen>
#include <QGuiApplication>
#include <QFont>
#include <QSizePolicy>
#include <QSysInfo>
#include <QJsonArray>
#include <algorithm>
#include <functional>

namespace {

static const QString BG = QStringLiteral("#282828");
static const QString OUTER = QStringLiteral("#3a3a3a");
static const QString CARD = QStringLiteral("#444444");

class NoWheelSlider final : public QSlider
{
public:
    explicit NoWheelSlider(Qt::Orientation orientation, QWidget *parent = nullptr)
        : QSlider(orientation, parent) {}
protected:
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

class NoWheelComboBox final : public QComboBox
{
public:
    explicit NoWheelComboBox(QWidget *parent = nullptr) : QComboBox(parent) {}
protected:
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

static QString localFromUefiPath(const QString &esp, QString path)
{
    path = path.trimmed();
    if (path.isEmpty() || path.compare("none", Qt::CaseInsensitive) == 0 ||
        path.compare("off", Qt::CaseInsensitive) == 0)
        return {};
    path.replace('\\', '/');
    while (path.startsWith('/')) path.remove(0, 1);
    return QDir(esp).filePath(path);
}

static QMap<QString, QString> readTopLevelConfig(const QString &configPath)
{
    QMap<QString, QString> result;
    QFile file(configPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return result;

    int depth = 0;
    const QStringList lines = QString::fromUtf8(file.readAll()).split('\n');
    const QRegularExpression keyRx(QStringLiteral(R"(^\s*([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$)"));
    for (QString line : lines) {
        const QString trimmed = line.trimmed();
        if (depth == 0 && !trimmed.startsWith('#')) {
            const auto match = keyRx.match(line);
            if (match.hasMatch()) {
                QString value = match.captured(2).trimmed();
                if (value.startsWith('"') && value.endsWith('"') && value.size() >= 2)
                    value = value.mid(1, value.size() - 2);
                result.insert(match.captured(1).toLower(), value);
            }
        }
        if (!trimmed.startsWith('#')) {
            depth += line.count('{');
            depth -= line.count('}');
            depth = qMax(0, depth);
        }
    }
    return result;
}

static QString mountedEspWithVisor()
{
    QProcess findmnt;
    findmnt.start("findmnt", {"-rn", "-o", "TARGET,FSTYPE"});
    if (!findmnt.waitForFinished(3000) || findmnt.exitCode() != 0)
        return {};

    const QStringList lines = QString::fromLocal8Bit(findmnt.readAllStandardOutput())
                                  .split('\n', Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QStringList fields = line.trimmed().split(QRegularExpression("\\s+"));
        if (fields.size() < 2 || fields.last().compare("vfat", Qt::CaseInsensitive) != 0)
            continue;
        const QString mount = fields.first();
        if (QFileInfo(mount + "/EFI/visor/boot.conf").isFile()) return mount;
    }
    const QStringList candidates = {"/boot/efi", "/efi", "/boot"};
    for (const QString &mount : candidates)
        if (QFileInfo(mount + "/EFI/visor/boot.conf").isFile()) return mount;
    return {};
}

static QString detectVisorEsp()
{
    QString mounted = mountedEspWithVisor();
    if (!mounted.isEmpty()) return mounted;

    // Find actual GPT EFI System Partitions rather than guessing that any FAT
    // volume is the ESP. lsblk JSON keeps mount paths and device names intact.
    QProcess lsblk;
    lsblk.start("lsblk", {"-J", "-p", "-o", "NAME,FSTYPE,PARTTYPE,MOUNTPOINT"});
    if (!lsblk.waitForFinished(4000) || lsblk.exitCode() != 0) return {};

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(lsblk.readAllStandardOutput(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) return {};

    QStringList candidates;
    std::function<void(const QJsonArray&)> walk = [&](const QJsonArray &devices) {
        for (const QJsonValue &value : devices) {
            if (!value.isObject()) continue;
            const QJsonObject item = value.toObject();
            const QString fs = item.value("fstype").toString();
            const QString type = item.value("parttype").toString().toLower();
            const QString name = item.value("name").toString();
            const QString mount = item.value("mountpoint").toString();
            const bool espType = type == "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
            if (espType && fs.compare("vfat", Qt::CaseInsensitive) == 0 && !name.isEmpty()) {
                if (!mount.isEmpty()) {
                    if (QFileInfo(mount + "/EFI/visor/boot.conf").isFile())
                        candidates.prepend(mount);
                } else {
                    candidates.append(name);
                }
            }
            const QJsonValue children = item.value("children");
            if (children.isArray()) walk(children.toArray());
        }
    };
    walk(doc.object().value("blockdevices").toArray());

    for (const QString &candidate : candidates) {
        if (QFileInfo(candidate + "/EFI/visor/boot.conf").isFile())
            return candidate;
        if (candidate.startsWith('/')) {
            // Already-mounted candidate paths are handled above; mount through
            // udisks so desktop PolicyKit permissions and mount ownership apply.
            QProcess mount;
            mount.start("udisksctl", {"mount", "-b", candidate});
            if (!mount.waitForStarted(1500) || !mount.waitForFinished(8000) ||
                mount.exitStatus() != QProcess::NormalExit || mount.exitCode() != 0)
                continue;
            const QString output = QString::fromLocal8Bit(mount.readAllStandardOutput());
            const auto match = QRegularExpression(R"( at (/.+?)\.?$)").match(output.trimmed());
            if (match.hasMatch()) {
                const QString point = match.captured(1);
                if (QFileInfo(point + "/EFI/visor/boot.conf").isFile()) return point;
            }
            // Some udisks versions omit the final full stop or mount path.
            mounted = mountedEspWithVisor();
            if (!mounted.isEmpty()) return mounted;
        }
    }
    return {};
}

static bool isSbcHardware()
{
    const QString arch = QSysInfo::currentCpuArchitecture().toLower();
    if (arch.contains("arm") || arch.contains("aarch64")) return true;
    QFile model("/proc/device-tree/model");
    return model.exists();
}

static QString sbcModel()
{
    QFile model("/proc/device-tree/model");
    if (model.open(QIODevice::ReadOnly)) {
        QString value = QString::fromUtf8(model.readAll()).trimmed();
        value.remove(QChar::Null);
        if (!value.isEmpty()) return value;
    }
    return QSysInfo::prettyProductName() + " (" + QSysInfo::currentCpuArchitecture() + ")";
}

static QStringList imageFilters()
{
    return {"*.png", "*.jpg", "*.jpeg", "*.bmp", "*.webp"};
}

static QImage loadThumb(const QString &path, const QSize &size)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QSize scaled = reader.size();
    if (scaled.isValid()) {
        scaled.scale(size, Qt::KeepAspectRatio);
        reader.setScaledSize(scaled);
    }
    QImage image = reader.read();
    if (image.isNull()) return {};
    if (image.size().width() > size.width() || image.size().height() > size.height())
        image = image.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return image;
}

static QStringList pngFilesIn(const QString &dirPath)
{
    QDir dir(dirPath);
    if (!dir.exists()) return {};
    return dir.entryList({"*.png", "*.PNG"}, QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
}

static QString cleanPackName(QString name)
{
    name = name.trimmed().toLower();
    name.replace(QRegularExpression("[^a-z0-9_-]+"), "-");
    while (name.startsWith('-')) name.remove(0, 1);
    while (name.endsWith('-')) name.chop(1);
    if (name.isEmpty()) name = "custom-pack";
    return name.left(40);
}

static QString buttonStyle()
{
    return QStringLiteral(
        "QPushButton { background:#444444; color:white; border:1px solid #222222;"
        " border-radius:16px; font-size:22px; font-weight:bold; padding:8px 16px; }"
        "QPushButton:hover { background:#555555; }"
        "QPushButton:pressed { background:#333333; }");
}

static QString comboStyle()
{
    return QStringLiteral(
        "QComboBox { background:#444444; color:white; border:1px solid #222222;"
        " border-radius:16px; font-size:22px; padding:8px 16px; min-height:48px; }"
        "QComboBox QAbstractItemView { background:#4a4a4a; color:white;"
        " selection-background-color:#5f5f5f; outline:none; padding:6px; }");
}

static QString sliderStyle()
{
    return QStringLiteral(
        "QSlider { background:transparent; border:0px; }"
        "QSlider::groove:horizontal { background:#666666; height:14px; border-radius:7px; }"
        "QSlider::sub-page:horizontal { background:#4aa3ff; height:14px; border-radius:7px; }"
        "QSlider::add-page:horizontal { background:#666666; height:14px; border-radius:7px; }"
        "QSlider::handle:horizontal { background:white; border:0px; border-radius:16px;"
        " width:30px; height:30px; margin:-9px 0; }");
}

class VisorPreview final : public QWidget
{
public:
    VisorPreview(const QString &background, const QString &linuxIcon,
                 const QString &recoveryIcon, const QString &textColour,
                 int titleSize, int nameSize, const QString &powerPosition,
                 QWidget *parent = nullptr)
        : QWidget(parent), m_powerPosition(powerPosition),
          m_textColour(QColor(textColour)),
          m_titleSize(titleSize), m_nameSize(nameSize)
    {
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        setAttribute(Qt::WA_DeleteOnClose, true);
        setFocusPolicy(Qt::StrongFocus);
        m_bg.load(background);
        m_linux.load(linuxIcon);
        m_recovery.load(recoveryIcon);

        connect(&m_timer, &QTimer::timeout, this, [this]() {
            if (m_elapsed.elapsed() >= 5000) {
                m_timer.stop();
                close();
                return;
            }
            update();
        });
        m_timer.setInterval(40);
    }

    void startPreview()
    {
        showFullScreen();
        raise();
        activateWindow();
        setFocus(Qt::ActiveWindowFocusReason);
        m_elapsed.start();
        m_timer.start();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QRect area = rect();

        if (!m_bg.isNull()) {
            const QSize scaled = m_bg.size().scaled(area.size(), Qt::KeepAspectRatioByExpanding);
            const QRect target((area.width() - scaled.width()) / 2,
                               (area.height() - scaled.height()) / 2,
                               scaled.width(), scaled.height());
            p.drawPixmap(target, m_bg);
            p.fillRect(area, QColor(0, 0, 0, 92));
        } else {
            p.fillRect(area, QColor("#18202b"));
        }

        const int elapsed = qBound(0, int(m_elapsed.elapsed()), 5000);
        const int remaining = qMax(0, 5 - elapsed / 1000);
        p.fillRect(QRect(0, 0, width(), 9), QColor(0, 0, 0, 160));
        p.fillRect(QRect(0, 0, qRound(width() * (5000 - elapsed) / 5000.0), 9),
                   m_textColour.isValid() ? m_textColour : QColor("#4aa3ff"));

        QFont infoFont("DejaVu Sans");
        infoFont.setPixelSize(16);
        p.setFont(infoFont);
        p.setPen(QColor(255, 255, 255, 220));
        p.drawText(QRect(20, 16, width() - 40, 28), Qt::AlignCenter,
                   QString("Preview  ·  returning to Settings in %1s").arg(remaining));

        QFont titleFont("DejaVu Sans");
        titleFont.setPixelSize(qBound(28, m_titleSize, 120));
        titleFont.setBold(true);
        p.setFont(titleFont);
        p.setPen(m_textColour.isValid() ? m_textColour : Qt::white);
        p.drawText(QRect(24, height() / 5, width() - 48, m_titleSize + 28),
                   Qt::AlignHCenter | Qt::AlignVCenter, QStringLiteral("Alternix"));

        const int iconSize = qBound(64, qMin(width() / 7, height() / 5), 150);
        const int gap = qMax(70, width() / 14);
        const int total = iconSize * 2 + gap;
        const int startX = (width() - total) / 2;
        const int iconY = height() / 2 - iconSize / 2 - 14;

        drawEntry(p, QRect(startX, iconY, iconSize, iconSize), m_linux,
                  QStringLiteral("Alternix"));
        drawEntry(p, QRect(startX + iconSize + gap, iconY, iconSize, iconSize),
                  m_recovery.isNull() ? m_linux : m_recovery,
                  QStringLiteral("Alternix (recovery)"));

        drawPowerActions(p);

        QFont hintFont("DejaVu Sans");
        hintFont.setPixelSize(16);
        p.setFont(hintFont);
        p.setPen(QColor(255, 255, 255, 190));
        p.drawText(QRect(20, height() - 42, width() - 40, 24), Qt::AlignCenter,
                   QStringLiteral("Tap anywhere or press Esc to close preview"));
    }

    void mousePressEvent(QMouseEvent *) override { close(); }
    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape || event->key() == Qt::Key_Return ||
            event->key() == Qt::Key_Enter) {
            close();
            return;
        }
        QWidget::keyPressEvent(event);
    }

private:
    QPixmap m_bg, m_linux, m_recovery;
    QString m_powerPosition;
    QColor m_textColour;
    int m_titleSize = 72;
    int m_nameSize = 28;
    QTimer m_timer;
    QElapsedTimer m_elapsed;

    void drawEntry(QPainter &p, const QRect &iconRect, const QPixmap &icon,
                   const QString &name)
    {
        if (!icon.isNull()) {
            const QSize scaled = icon.size().scaled(iconRect.size(), Qt::KeepAspectRatio);
            const QRect target(iconRect.center().x() - scaled.width() / 2,
                               iconRect.center().y() - scaled.height() / 2,
                               scaled.width(), scaled.height());
            p.drawPixmap(target, icon);
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(255, 255, 255, 35));
            p.drawRoundedRect(iconRect, 18, 18);
            p.setPen(Qt::white);
            QFont fallback("DejaVu Sans");
            fallback.setPixelSize(iconRect.width() / 2);
            fallback.setBold(true);
            p.setFont(fallback);
            p.drawText(iconRect, Qt::AlignCenter, QStringLiteral("A"));
        }

        QFont labelFont("DejaVu Sans");
        labelFont.setPixelSize(qBound(12, m_nameSize, 48));
        p.setFont(labelFont);
        p.setPen(m_textColour.isValid() ? m_textColour : Qt::white);
        QRect label(iconRect.left() - 55, iconRect.bottom() + 8,
                    iconRect.width() + 110, qMax(30, m_nameSize + 12));
        p.drawText(label, Qt::AlignHCenter | Qt::AlignTop, name);
    }

    void drawPowerActions(QPainter &p)
    {
        const bool left = m_powerPosition.endsWith("left");
        const bool top = m_powerPosition.startsWith("top");
        const int margin = qMax(22, width() / 40);
        const int lineH = qMax(30, m_nameSize + 12);
        const int boxW = qMax(170, width() / 7);
        const int boxH = lineH * 3 + 28;
        const int x = left ? margin : width() - boxW - margin;
        const int y = top ? 64 + margin : height() - boxH - margin - 42;
        const QRect box(x, y, boxW, boxH);

        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 115));
        p.drawRoundedRect(box, 18, 18);

        QFont powerFont("DejaVu Sans");
        powerFont.setPixelSize(qBound(14, m_nameSize, 34));
        p.setFont(powerFont);
        const QStringList labels = {"Power", "Reboot", "Firmware"};
        const QColor colours[] = {QColor("#ff7777"), QColor("#ffca6a"), QColor("#75d994")};
        for (int i = 0; i < labels.size(); ++i) {
            p.setPen(colours[i]);
            p.drawText(QRect(x + 16, y + 12 + i * lineH, boxW - 32, lineH),
                       (left ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter,
                       labels[i]);
        }
    }
};

class VisorSettingsPage final : public QWidget
{
public:
    explicit VisorSettingsPage(QStackedWidget *stack, QWidget *parent = nullptr)
        : QWidget(parent), m_stack(stack)
    {
        setStyleSheet(QString("background:%1; color:white; font-family:Sans;").arg(BG));
        m_settings = new QSettings(QDir::homePath() + "/.config/Alternix/osm-settings.conf",
                                   QSettings::IniFormat, this);

        QVBoxLayout *root = new QVBoxLayout(this);
        root->setContentsMargins(28, 24, 28, 24);
        root->setSpacing(16);

        QLabel *title = new QLabel("Bootloader — x86 UEFI");
        title->setAlignment(Qt::AlignCenter);
        title->setStyleSheet("font-size:38px; font-weight:bold; color:white;");
        root->addWidget(title);

        m_status = new QLabel;
        m_status->setWordWrap(true);
        m_status->setStyleSheet("font-size:18px; color:#bbbbbb; background:#3a3a3a;"
                                " border-radius:18px; padding:14px;");
        root->addWidget(m_status);

        QScrollArea *scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        QScroller::grabGesture(scroll->viewport(), QScroller::LeftMouseButtonGesture);

        QWidget *content = new QWidget(scroll);
        QVBoxLayout *contentLayout = new QVBoxLayout(content);
        contentLayout->setContentsMargins(0, 0, 0, 0);
        contentLayout->setSpacing(18);

        QFrame *outer = new QFrame(content);
        outer->setStyleSheet(QString("QFrame { background:%1; border-radius:32px; }").arg(OUTER));
        QVBoxLayout *outerLayout = new QVBoxLayout(outer);
        outerLayout->setContentsMargins(22, 22, 22, 22);
        outerLayout->setSpacing(18);

        outerLayout->addWidget(makeBackgroundCard());
        outerLayout->addWidget(makeIconPackCard());
        outerLayout->addWidget(makeTextCard());
        outerLayout->addWidget(makePowerCard());

        contentLayout->addWidget(outer);
        contentLayout->addStretch();
        scroll->setWidget(content);
        root->addWidget(scroll, 1);

        QHBoxLayout *actions = new QHBoxLayout;
        QPushButton *back = new QPushButton("❮");
        back->setStyleSheet(buttonStyle());
        back->setFixedSize(120, 58);
        connect(back, &QPushButton::clicked, this, [this]() {
            if (m_stack) m_stack->setCurrentIndex(0);
        });

        m_apply = new QPushButton("Apply & Preview");
        m_apply->setStyleSheet("QPushButton { background:#33aaff; color:white; border:0px;"
                               " border-radius:16px; font-size:22px; font-weight:bold; padding:8px 18px; }"
                               "QPushButton:hover { background:#55bbff; }"
                               "QPushButton:pressed { background:#2299dd; }");
        m_apply->setMinimumHeight(58);
        connect(m_apply, &QPushButton::clicked, this, [this]() { applyAndPreview(); });
        actions->addWidget(back);
        actions->addStretch();
        actions->addWidget(m_apply);
        root->addLayout(actions);

        loadEspAndSettings();
        loadWallpaperTiles();
        loadIconPacks();
    }

private:
    QStackedWidget *m_stack = nullptr;
    QSettings *m_settings = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_bgPreview = nullptr;
    QLabel *m_bgName = nullptr;
    QLabel *m_nameSizeLabel = nullptr;
    QLabel *m_titleSizeLabel = nullptr;
    QSlider *m_nameSize = nullptr;
    QSlider *m_titleSize = nullptr;
    QComboBox *m_iconPack = nullptr;
    QComboBox *m_powerPosition = nullptr;
    QPushButton *m_apply = nullptr;
    QGridLayout *m_wallpaperGrid = nullptr;
    QWidget *m_wallpaperGridWidget = nullptr;
    QString m_esp;
    QString m_bootConf;
    QString m_backgroundPath;
    QString m_wallpaperDir;
    QString m_iconPackPath;
    QString m_textColour = "#ffffff";
    QString m_powerPos = "bottomright";
    bool m_backgroundChanged = false;
    bool m_clearBackground = false;
    bool m_iconPackChanged = false;
    QList<QPushButton*> m_colourButtons;

    static const QStringList colours()
    {
        return {"#ffffff", "#d9e2f2", "#80d8ff", "#ffcc80",
                "#ff8a80", "#b39ddb", "#a5d6a7", "#f8bbd0",
                "#ffeb3b", "#111111"};
    }

    QFrame *makeCard(const QString &heading)
    {
        QFrame *card = new QFrame;
        card->setStyleSheet(QString("QFrame { background:%1; border-radius:26px; }").arg(CARD));
        QVBoxLayout *layout = new QVBoxLayout(card);
        layout->setContentsMargins(20, 18, 20, 18);
        layout->setSpacing(12);
        QLabel *label = new QLabel(heading, card);
        label->setStyleSheet("font-size:27px; font-weight:bold; color:white;");
        layout->addWidget(label);
        return card;
    }

    QWidget *makeBackgroundCard()
    {
        QFrame *card = makeCard("Boot Background");
        QVBoxLayout *layout = qobject_cast<QVBoxLayout*>(card->layout());
        m_bgPreview = new QLabel;
        m_bgPreview->setMinimumHeight(110);
        m_bgPreview->setMaximumHeight(150);
        m_bgPreview->setAlignment(Qt::AlignCenter);
        m_bgPreview->setStyleSheet("background:#303030; border-radius:16px; color:#aaaaaa;"
                                   " font-size:18px;");
        m_bgName = new QLabel("No background selected");
        m_bgName->setWordWrap(true);
        m_bgName->setStyleSheet("font-size:17px; color:#cccccc;");
        layout->addWidget(m_bgPreview);
        layout->addWidget(m_bgName);
        QLabel *imageNote = new QLabel("Selected images are converted to PNG and copied to the EFI partition for the Bootloader.");
        imageNote->setWordWrap(true);
        imageNote->setStyleSheet("font-size:16px; color:#bbbbbb;");
        layout->addWidget(imageNote);

        QWidget *galleryHeader = new QWidget(card);
        QHBoxLayout *headerRow = new QHBoxLayout(galleryHeader);
        headerRow->setContentsMargins(0, 0, 0, 0);
        QLabel *galleryLabel = new QLabel("Wallpapers");
        galleryLabel->setStyleSheet("font-size:20px; font-weight:bold;");
        QPushButton *folder = new QPushButton("Folder…");
        folder->setStyleSheet(buttonStyle());
        folder->setMinimumHeight(44);
        connect(folder, &QPushButton::clicked, this, [this]() {
            const QString dir = QFileDialog::getExistingDirectory(
                this, "Select Wallpaper Folder", m_wallpaperDir.isEmpty()
                    ? QDir::homePath() + "/Pictures/wallpapers" : m_wallpaperDir);
            if (dir.isEmpty()) return;
            m_wallpaperDir = dir;
            QSettings paper(QDir::homePath() + "/.config/Alternix/osm-paper.conf",
                            QSettings::IniFormat);
            paper.setValue("last/folder", dir);
            paper.sync();
            loadWallpaperTiles();
        });
        headerRow->addWidget(galleryLabel);
        headerRow->addStretch();
        headerRow->addWidget(folder);
        layout->addWidget(galleryHeader);

        m_wallpaperGridWidget = new QWidget(card);
        m_wallpaperGrid = new QGridLayout(m_wallpaperGridWidget);
        m_wallpaperGrid->setContentsMargins(0, 0, 0, 0);
        m_wallpaperGrid->setHorizontalSpacing(8);
        m_wallpaperGrid->setVerticalSpacing(8);
        layout->addWidget(m_wallpaperGridWidget);

        QHBoxLayout *fileRow = new QHBoxLayout;
        QPushButton *browse = new QPushButton("Choose Image…");
        browse->setStyleSheet(buttonStyle());
        browse->setMinimumHeight(52);
        connect(browse, &QPushButton::clicked, this, [this]() {
            const QString file = QFileDialog::getOpenFileName(
                this, "Select Bootloader Background", m_wallpaperDir.isEmpty()
                    ? QDir::homePath() : m_wallpaperDir,
                "Images (*.png *.jpg *.jpeg *.bmp *.webp)");
            if (file.isEmpty()) return;
            setBackground(file, true);
        });
        QPushButton *clear = new QPushButton("Solid Background");
        clear->setStyleSheet(buttonStyle());
        clear->setMinimumHeight(52);
        connect(clear, &QPushButton::clicked, this, [this]() {
            m_backgroundPath.clear();
            m_backgroundChanged = true;
            m_clearBackground = true;
            updateBackgroundPreview();
            updateWallpaperSelection();
        });
        fileRow->addWidget(browse);
        fileRow->addWidget(clear);
        layout->addLayout(fileRow);
        return card;
    }

    QWidget *makeIconPackCard()
    {
        QFrame *card = makeCard("Icon Pack");
        QVBoxLayout *layout = qobject_cast<QVBoxLayout*>(card->layout());
        QWidget *row = new QWidget(card);
        QHBoxLayout *h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        m_iconPack = new NoWheelComboBox(row);
        m_iconPack->setStyleSheet(comboStyle());
        m_iconPack->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        m_iconPack->setMinimumContentsLength(8);
        QPushButton *browse = new QPushButton("Browse…", row);
        browse->setStyleSheet(buttonStyle());
        browse->setMinimumHeight(58);
        h->addWidget(m_iconPack, 1);
        h->addWidget(browse);
        layout->addWidget(row);
        QLabel *note = new QLabel("A custom pack should contain linux.png; optional files are recovery.png, power_shutdown.png, power_reboot.png and power_firmware.png.");
        note->setWordWrap(true);
        note->setStyleSheet("font-size:16px; color:#bbbbbb;");
        layout->addWidget(note);

        connect(browse, &QPushButton::clicked, this, [this]() {
            const QString dir = QFileDialog::getExistingDirectory(
                this, "Select Bootloader Icon Pack", QDir::homePath() + "/Pictures");
            if (dir.isEmpty()) return;
            if (!QFileInfo(dir + "/linux.png").isFile()) {
                QMessageBox::warning(this, "Bootloader Icon Pack",
                    "The selected folder must contain linux.png.");
                return;
            }
            int idx = -1;
            for (int i = 0; i < m_iconPack->count(); ++i) {
                if (m_iconPack->itemData(i).toString() == dir) { idx = i; break; }
            }
            if (idx < 0) {
                m_iconPack->addItem("Custom: " + QFileInfo(dir).fileName(), dir);
                idx = m_iconPack->count() - 1;
            }
            m_iconPack->setCurrentIndex(idx);
        });
        connect(m_iconPack, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) {
            m_iconPackChanged = true;
            m_iconPackPath = m_iconPack->currentData().toString();
        });
        return card;
    }

    QWidget *makeTextCard()
    {
        QFrame *card = makeCard("Menu Text");
        QVBoxLayout *layout = qobject_cast<QVBoxLayout*>(card->layout());

        QWidget *titleRow = new QWidget(card);
        QHBoxLayout *titleLayout = new QHBoxLayout(titleRow);
        titleLayout->setContentsMargins(0, 0, 0, 0);
        QLabel *titleLabel = new QLabel("Title Size");
        m_titleSizeLabel = new QLabel("72 px");
        m_titleSizeLabel->setStyleSheet("color:#bbbbbb; font-size:18px;");
        titleLayout->addWidget(titleLabel);
        titleLayout->addStretch();
        titleLayout->addWidget(m_titleSizeLabel);
        layout->addWidget(titleRow);
        m_titleSize = new NoWheelSlider(Qt::Horizontal, card);
        m_titleSize->setRange(32, 120);
        m_titleSize->setValue(72);
        m_titleSize->setStyleSheet(sliderStyle());
        layout->addWidget(m_titleSize);

        QWidget *nameRow = new QWidget(card);
        QHBoxLayout *nameLayout = new QHBoxLayout(nameRow);
        nameLayout->setContentsMargins(0, 0, 0, 0);
        QLabel *nameLabel = new QLabel("Entry Font Size");
        m_nameSizeLabel = new QLabel("28 px");
        m_nameSizeLabel->setStyleSheet("color:#bbbbbb; font-size:18px;");
        nameLayout->addWidget(nameLabel);
        nameLayout->addStretch();
        nameLayout->addWidget(m_nameSizeLabel);
        layout->addWidget(nameRow);
        m_nameSize = new NoWheelSlider(Qt::Horizontal, card);
        m_nameSize->setRange(12, 48);
        m_nameSize->setValue(28);
        m_nameSize->setStyleSheet(sliderStyle());
        layout->addWidget(m_nameSize);

        connect(m_titleSize, &QSlider::valueChanged, this, [this](int value) {
            m_titleSizeLabel->setText(QString::number(value) + " px");
        });
        connect(m_nameSize, &QSlider::valueChanged, this, [this](int value) {
            m_nameSizeLabel->setText(QString::number(value) + " px");
        });

        QLabel *colourLabel = new QLabel("Font Colour");
        colourLabel->setStyleSheet("font-size:21px; font-weight:bold;");
        layout->addWidget(colourLabel);
        QGridLayout *grid = new QGridLayout;
        grid->setSpacing(10);
        for (int i = 0; i < colours().size(); ++i) {
            const QString hex = colours().at(i);
            QPushButton *swatch = new QPushButton(card);
            swatch->setFixedSize(52, 48);
            swatch->setProperty("visorColour", hex);
            swatch->setStyleSheet(QString("QPushButton { background:%1; border-radius:12px; border:2px solid #222; }").arg(hex));
            grid->addWidget(swatch, i / 5, i % 5, Qt::AlignCenter);
            m_colourButtons.append(swatch);
            connect(swatch, &QPushButton::clicked, this, [this, hex]() {
                m_textColour = hex;
                updateColourSwatches();
            });
        }
        QPushButton *custom = new QPushButton("Custom Colour…", card);
        custom->setStyleSheet(buttonStyle());
        custom->setMinimumHeight(50);
        connect(custom, &QPushButton::clicked, this, [this]() {
            const QColor chosen = QColorDialog::getColor(QColor(m_textColour), this,
                                                          "Bootloader Font Colour");
            if (!chosen.isValid()) return;
            m_textColour = chosen.name(QColor::HexRgb);
            updateColourSwatches();
        });
        layout->addLayout(grid);
        layout->addWidget(custom);
        return card;
    }

    QWidget *makePowerCard()
    {
        QFrame *card = makeCard("Power / Reboot / Firmware Position");
        QVBoxLayout *layout = qobject_cast<QVBoxLayout*>(card->layout());
        m_powerPosition = new NoWheelComboBox(card);
        m_powerPosition->setStyleSheet(comboStyle());
        m_powerPosition->addItem("Bottom Right", "bottomright");
        m_powerPosition->addItem("Bottom Left", "bottomleft");
        m_powerPosition->addItem("Top Right", "topright");
        m_powerPosition->addItem("Top Left", "topleft");
        layout->addWidget(m_powerPosition);
        QLabel *note = new QLabel("The Bootloader stacks the three power actions together in the selected corner.");
        note->setWordWrap(true);
        note->setStyleSheet("font-size:16px; color:#bbbbbb;");
        layout->addWidget(note);
        connect(m_powerPosition, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) { m_powerPos = m_powerPosition->currentData().toString(); });
        return card;
    }

    void loadEspAndSettings()
    {
        m_esp = detectVisorEsp();
        if (m_esp.isEmpty()) {
            m_status->setText("No Alternix Bootloader configuration was found on an EFI System Partition. The page checked mounted partitions and attempted to mount detected GPT EFI System Partitions. Check that the EFI partition contains EFI/visor/boot.conf and that udisksctl is available.");
            m_apply->setEnabled(false);
            return;
        }
        m_bootConf = m_esp + "/EFI/visor/boot.conf";
        const QMap<QString, QString> cfg = readTopLevelConfig(m_bootConf);
        const QString bg = localFromUefiPath(m_esp, cfg.value("background"));
        if (!bg.isEmpty() && QFileInfo(bg).isFile()) {
            m_backgroundPath = bg;
            m_bgName->setText(QFileInfo(bg).fileName());
        } else {
            m_bgName->setText("No configured image — the Bootloader will use its plain background.");
        }
        const int savedTitle = m_settings->value("Visor/TitleSize", 72).toInt();
        const int savedName = m_settings->value("Visor/NameSize", 28).toInt();
        m_titleSize->setValue(qBound(32, cfg.value("title_size", QString::number(savedTitle)).toInt(), 120));
        m_nameSize->setValue(qBound(12, cfg.value("name_size", QString::number(savedName)).toInt(), 48));
        const QString savedColour = cfg.value("name_color",
            m_settings->value("Visor/TextColour", "#ffffff").toString()).trimmed();
        if (QColor(savedColour).isValid()) m_textColour = QColor(savedColour).name(QColor::HexRgb);
        const QString pos = cfg.value("power_position",
            m_settings->value("Visor/PowerPosition", "bottomright").toString()).trimmed().toLower();
        const int posIndex = m_powerPosition->findData(pos);
        if (posIndex >= 0) m_powerPosition->setCurrentIndex(posIndex);
        m_powerPos = m_powerPosition->currentData().toString();
        m_status->setText("Bootloader detected on " + m_esp + ". Changes are written to the existing EFI/visor/boot.conf configuration and take effect on the next boot.");
        updateBackgroundPreview();
        updateColourSwatches();
    }

    void loadWallpaperTiles()
    {
        if (!m_wallpaperGrid) return;
        while (QLayoutItem *item = m_wallpaperGrid->takeAt(0)) {
            if (item->widget()) item->widget()->deleteLater();
            delete item;
        }
        if (m_wallpaperDir.isEmpty()) {
            QSettings paper(QDir::homePath() + "/.config/Alternix/osm-paper.conf",
                            QSettings::IniFormat);
            m_wallpaperDir = paper.value("last/folder").toString();
            if (m_wallpaperDir.startsWith("~/"))
                m_wallpaperDir = QDir::homePath() + m_wallpaperDir.mid(1);
            if (m_wallpaperDir.isEmpty() || !QDir(m_wallpaperDir).exists())
                m_wallpaperDir = QDir::homePath() + "/Pictures/wallpapers";
        }
        QDir dir(m_wallpaperDir);
        const QStringList files = dir.entryList(imageFilters(), QDir::Files, QDir::Name);
        int added = 0;
        for (const QString &file : files) {
            if (added >= 48) break;
            const QString path = dir.absoluteFilePath(file);
            QImage thumb = loadThumb(path, QSize(150, 82));
            if (thumb.isNull()) continue;
            QToolButton *button = new QToolButton(m_wallpaperGridWidget);
            button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
            button->setIcon(QIcon(QPixmap::fromImage(thumb)));
            button->setIconSize(QSize(132, 72));
            button->setText(QFileInfo(file).completeBaseName());
            button->setToolTip(path);
            button->setCheckable(true);
            button->setMinimumSize(142, 112);
            button->setStyleSheet("QToolButton { color:white; background:#383838; border:2px solid #222; border-radius:12px; padding:4px; font-size:14px; }"
                                  "QToolButton:checked { border:3px solid #4aa3ff; background:#505050; }");
            connect(button, &QToolButton::clicked, this, [this, path]() {
                setBackground(path, true);
            });
            m_wallpaperGrid->addWidget(button, added / 3, added % 3);
            ++added;
        }
        if (added == 0) {
            QLabel *empty = new QLabel("No wallpapers found in " + m_wallpaperDir);
            empty->setWordWrap(true);
            empty->setStyleSheet("font-size:16px; color:#aaaaaa;");
            m_wallpaperGrid->addWidget(empty, 0, 0, 1, 3);
        }
        updateWallpaperSelection();
    }

    void loadIconPacks()
    {
        if (!m_iconPack) return;
        m_iconPack->blockSignals(true);
        m_iconPack->clear();
        m_iconPack->addItem("Bootloader Default", QString());
        QString currentPack;
        if (!m_esp.isEmpty()) {
            const QString iconsRoot = m_esp + "/EFI/visor/icons";
            const QStringList candidates = {
                iconsRoot + "/packs",
                QDir::homePath() + "/.local/share/Alternix/visor/icon-packs",
                "/usr/share/alternix/visor/icon-packs"
            };
            for (const QString &base : candidates) {
                QDir d(base);
                const QStringList dirs = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
                for (const QString &name : dirs) {
                    const QString path = d.absoluteFilePath(name);
                    if (!QFileInfo(path + "/linux.png").isFile()) continue;
                    bool exists = false;
                    for (int i = 0; i < m_iconPack->count(); ++i)
                        if (m_iconPack->itemData(i).toString() == path) exists = true;
                    if (!exists) m_iconPack->addItem(name, path);
                }
            }
            QFile conf(m_bootConf);
            if (conf.open(QIODevice::ReadOnly | QIODevice::Text)) {
                const QString data = QString::fromUtf8(conf.readAll());
                const auto match = QRegularExpression(
                    R"(name\s*=\s*"Alternix"[\s\S]*?icon\s*=\s*\\EFI\\visor\\icons\\packs\\([^\\/\r\n]+))",
                    QRegularExpression::CaseInsensitiveOption).match(data);
                if (match.hasMatch()) currentPack = match.captured(1);
            }
            for (int i = 0; i < m_iconPack->count(); ++i) {
                const QString path = m_iconPack->itemData(i).toString();
                if (!currentPack.isEmpty() && QFileInfo(path).fileName() == currentPack) {
                    m_iconPack->setCurrentIndex(i);
                    break;
                }
            }
        }
        m_iconPackPath = m_iconPack->currentData().toString();
        m_iconPack->blockSignals(false);
    }

    void setBackground(const QString &path, bool markChanged)
    {
        if (!QFileInfo(path).isFile()) return;
        QImageReader reader(path);
        reader.setAutoTransform(true);
        if (reader.canRead() == false) {
            QMessageBox::warning(this, "Bootloader Background", "The selected image cannot be opened.");
            return;
        }
        m_backgroundPath = path;
        m_backgroundChanged = markChanged;
        m_clearBackground = false;
        updateBackgroundPreview();
        updateWallpaperSelection();
    }

    void updateBackgroundPreview()
    {
        if (m_clearBackground || m_backgroundPath.isEmpty()) {
            m_bgPreview->setPixmap(QPixmap());
            m_bgPreview->setText("Solid background");
            if (m_clearBackground) m_bgName->setText("Bootloader background will be cleared.");
            return;
        }
        QImage thumb = loadThumb(m_backgroundPath, QSize(360, 140));
        if (thumb.isNull()) {
            m_bgPreview->setPixmap(QPixmap());
            m_bgPreview->setText("Image preview unavailable");
        } else {
            m_bgPreview->setText(QString());
            m_bgPreview->setPixmap(QPixmap::fromImage(thumb));
        }
        m_bgName->setText(QFileInfo(m_backgroundPath).fileName());
    }

    void updateWallpaperSelection()
    {
        if (!m_wallpaperGridWidget) return;
        const auto buttons = m_wallpaperGridWidget->findChildren<QToolButton*>();
        for (QToolButton *button : buttons)
            button->setChecked(button->toolTip() == m_backgroundPath && !m_clearBackground);
    }

    void updateColourSwatches()
    {
        for (QPushButton *button : m_colourButtons) {
            const QString hex = button->property("visorColour").toString();
            button->setStyleSheet(QString(
                "QPushButton { background:%1; border-radius:12px; border:%2; }")
                .arg(hex, hex.compare(m_textColour, Qt::CaseInsensitive) == 0
                    ? QString("4px solid #4aa3ff") : QString("2px solid #222222")));
        }
    }

    void applyAndPreview()
    {
        m_esp = detectVisorEsp();
        if (m_esp.isEmpty() || !QFileInfo(m_esp + "/EFI/visor/boot.conf").isFile()) {
            QMessageBox::warning(this, "Bootloader Settings",
                "Could not find a mounted EFI System Partition containing EFI/visor/boot.conf.");
            return;
        }
        const QString packSource = m_iconPack->currentData().toString();
        if (!packSource.isEmpty() && !QFileInfo(packSource + "/linux.png").isFile()) {
            QMessageBox::warning(this, "Bootloader Icon Pack", "The selected icon pack no longer contains linux.png.");
            return;
        }

        QString backgroundTemp;
        if (m_backgroundChanged && !m_clearBackground) {
            QImageReader reader(m_backgroundPath);
            reader.setAutoTransform(true);
            const QImage image = reader.read();
            if (image.isNull()) {
                QMessageBox::warning(this, "Bootloader Background", "The selected image could not be decoded.");
                return;
            }
            QTemporaryFile temp(QDir::tempPath() + "/alternix-visor-bg-XXXXXX.png");
            temp.setAutoRemove(false);
            if (!temp.open()) {
                QMessageBox::warning(this, "Bootloader Background", "Could not create a temporary PNG.");
                return;
            }
            backgroundTemp = temp.fileName();
            temp.close();
            if (!image.save(backgroundTemp, "PNG")) {
                QFile::remove(backgroundTemp);
                QMessageBox::warning(this, "Bootloader Background", "Could not convert the selected image to PNG.");
                return;
            }
        }

        QJsonObject payload;
        payload.insert("background_action", m_backgroundChanged
            ? (m_clearBackground ? "clear" : "set") : "unchanged");
        payload.insert("background_file", backgroundTemp);
        payload.insert("icon_action", m_iconPackChanged);
        payload.insert("icon_source", packSource);
        payload.insert("icon_pack_name", cleanPackName(packSource.isEmpty()
            ? QStringLiteral("visor-default") : QFileInfo(packSource).fileName()));
        payload.insert("title_size", m_titleSize->value());
        payload.insert("name_size", m_nameSize->value());
        payload.insert("text_colour", m_textColour);
        payload.insert("power_position", m_powerPosition->currentData().toString());

        QTemporaryFile jsonFile(QDir::tempPath() + "/alternix-visor-settings-XXXXXX.json");
        jsonFile.setAutoRemove(false);
        if (!jsonFile.open()) {
            QFile::remove(backgroundTemp);
            QMessageBox::warning(this, "Bootloader Settings", "Could not create settings staging file.");
            return;
        }
        jsonFile.write(QJsonDocument(payload).toJson(QJsonDocument::Compact));
        const QString jsonPath = jsonFile.fileName();
        jsonFile.close();

        static const QString helper = QStringLiteral(R"PY(
import json, os, re, shutil, sys, tempfile
esp = os.path.realpath(sys.argv[1])
payload = json.load(open(sys.argv[2], 'r', encoding='utf-8'))
visor = os.path.join(esp, 'EFI', 'visor')
conf = os.path.join(visor, 'boot.conf')
if not os.path.isfile(conf):
    raise SystemExit('Visor boot.conf was not found on the EFI partition.')

# Stage the selected background using a fixed UEFI-friendly PNG filename.
bg_action = payload.get('background_action', 'unchanged')
if bg_action == 'set':
    source = payload.get('background_file', '')
    if not source or not os.path.isfile(source):
        raise SystemExit('The selected background image is no longer available.')
    bg_dir = os.path.join(visor, 'backgrounds')
    os.makedirs(bg_dir, exist_ok=True)
    shutil.copy2(source, os.path.join(bg_dir, 'alternix-wallpaper.png'))

# A custom icon pack is copied into the ESP so Visor never depends on /home.
icon_action = bool(payload.get('icon_action', False))
icon_source = payload.get('icon_source', '')
pack_name = re.sub(r'[^a-z0-9_-]+', '-', payload.get('icon_pack_name', 'custom-pack').lower()).strip('-')[:40] or 'custom-pack'
pack_dir = ''
if icon_action and icon_source:
    if not os.path.isdir(icon_source):
        raise SystemExit('The selected icon pack folder no longer exists.')
    source_root = os.path.realpath(icon_source)
    linux_source = os.path.realpath(os.path.join(icon_source, 'linux.png'))
    if not os.path.isfile(linux_source) or os.path.commonpath([source_root, linux_source]) != source_root:
        raise SystemExit('The selected icon pack must contain a linux.png inside its folder.')
    pack_dir = os.path.join(visor, 'icons', 'packs', pack_name)
    os.makedirs(pack_dir, exist_ok=True)
    if os.path.realpath(icon_source) != os.path.realpath(pack_dir):
        png_files = []
        for filename in os.listdir(icon_source):
            src = os.path.join(icon_source, filename)
            real_src = os.path.realpath(src)
            if filename.lower().endswith('.png') and os.path.isfile(real_src):
                try:
                    inside_pack = os.path.commonpath([source_root, real_src]) == source_root
                except ValueError:
                    inside_pack = False
                if inside_pack:
                    png_files.append((real_src, os.path.basename(filename)))
        if len(png_files) > 64:
            raise SystemExit('Icon packs are limited to 64 PNG files.')
        for src, filename in png_files:
            shutil.copy2(src, os.path.join(pack_dir, filename))

# Update only global UI keys in the header before the first boot-entry block.
updates = {
    'title_size': str(int(payload.get('title_size', 72))),
    'name_size': str(int(payload.get('name_size', 28))),
    'title_color': payload.get('text_colour', '#ffffff'),
    'name_color': payload.get('text_colour', '#ffffff'),
    'power_position': payload.get('power_position', 'bottomright'),
}
if bg_action == 'set':
    updates['background'] = r'\EFI\visor\backgrounds\alternix-wallpaper.png'
elif bg_action == 'clear':
    updates['background'] = None

if icon_action:
    updates['power_icons'] = '0'
    updates['shutdown_icon'] = None
    updates['reboot_icon'] = None
    updates['firmware_icon'] = None
    if icon_source:
        # Optional power icons: any missing file safely falls back to text.
        power = {
            'shutdown_icon': ('power_shutdown.png', 'shutdown.png'),
            'reboot_icon': ('power_reboot.png', 'reboot.png'),
            'firmware_icon': ('power_firmware.png', 'firmware.png'),
        }
        found = {}
        for key, names in power.items():
            for name in names:
                if os.path.isfile(os.path.join(pack_dir, name)):
                    found[key] = '\\EFI\\visor\\icons\\packs\\' + pack_name + '\\' + name
                    break
        if found:
            updates['power_icons'] = '1'
            updates['power_icon_size'] = '48'
            updates.update(found)

with open(conf, 'r', encoding='utf-8') as f:
    lines = f.readlines()
first_entry = len(lines)
for i, line in enumerate(lines):
    if re.match(r'^\s*(linux|windows|entry)\s*\{', line, re.I):
        first_entry = i
        break
header = lines[:first_entry]
tail = lines[first_entry:]
seen = set()
new_header = []
key_rx = re.compile(r'^\s*([A-Za-z0-9_]+)\s*=')
for line in header:
    match = key_rx.match(line)
    if match and match.group(1).lower() in updates:
        key = match.group(1).lower()
        if key not in seen:
            value = updates[key]
            if value is not None:
                new_header.append(key + '=' + str(value) + '\n')
            seen.add(key)
        continue
    new_header.append(line)
for key, value in updates.items():
    if key not in seen and value is not None:
        new_header.append(key + '=' + str(value) + '\n')

# Change only the two stock Alternix entries. Other user-added entries are kept.
if icon_action:
    if icon_source:
        linux_icon = '\\EFI\\visor\\icons\\packs\\' + pack_name + '\\linux.png'
        recovery_icon = '\\EFI\\visor\\icons\\packs\\' + pack_name + '\\recovery.png'
        if not os.path.isfile(os.path.join(pack_dir, 'recovery.png')):
            recovery_icon = linux_icon
    else:
        linux_icon = '\\EFI\\visor\\icons\\linux.png'
        recovery_icon = linux_icon
    depth = 0
    block = []
    in_block = False
    output = []
    def flush_block(lines):
        text = ''.join(lines)
        name_match = re.search(r'^\s*name\s*=\s*"([^"]+)"', text, re.M)
        if name_match and name_match.group(1) in ('Alternix', 'Alternix (recovery)'):
            chosen = recovery_icon if name_match.group(1) == 'Alternix (recovery)' else linux_icon
            result = []
            replaced = False
            for item in lines:
                if re.match(r'^\s*icon\s*=', item, re.I):
                    if not replaced:
                        result.append('    icon    = ' + chosen + '\n')
                        replaced = True
                else:
                    result.append(item)
            if not replaced:
                result.insert(1, '    icon    = ' + chosen + '\n')
            return result
        return lines
    for line in tail:
        if not in_block and re.match(r'^\s*(linux|windows|entry)\s*\{', line, re.I):
            in_block = True
            depth = 0
            block = []
        if in_block:
            block.append(line)
            if not line.lstrip().startswith('#'):
                depth += line.count('{') - line.count('}')
            if depth <= 0:
                output.extend(flush_block(block))
                block = []
                in_block = False
        else:
            output.append(line)
    if block:
        output.extend(flush_block(block))
    tail = output

# Write atomically on the ESP; all existing boot-entry definitions remain intact.
fd, temp = tempfile.mkstemp(prefix='.boot.conf.', dir=visor)
try:
    # Keep a one-time backup beside boot.conf before replacing it.
    backup = conf + '.alternix-backup'
    if not os.path.exists(backup):
        shutil.copy2(conf, backup)
    with os.fdopen(fd, 'w', encoding='utf-8', newline='') as f:
        f.writelines(new_header + tail)
        f.flush()
        os.fsync(f.fileno())
    os.replace(temp, conf)
except Exception:
    try: os.unlink(temp)
    except OSError: pass
    raise
os.sync()
print('Bootloader appearance settings saved.')
)PY");

        QProcess process;
        process.start("pkexec", {"python3", "-c", helper, m_esp, jsonPath});
        if (!process.waitForStarted(3000) || !process.waitForFinished(-1) ||
            process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
            const QString error = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
            QFile::remove(jsonPath);
            QFile::remove(backgroundTemp);
            QMessageBox::warning(this, "Bootloader Settings",
                error.isEmpty() ? "Could not update the Bootloader. Check that pkexec and a PolicyKit authentication agent are available."
                                : error);
            return;
        }
        QFile::remove(jsonPath);
        QFile::remove(backgroundTemp);

        // Remember the choices for the live preview and for the next visit.
        m_settings->setValue("Visor/TitleSize", m_titleSize->value());
        m_settings->setValue("Visor/NameSize", m_nameSize->value());
        m_settings->setValue("Visor/TextColour", m_textColour);
        m_settings->setValue("Visor/PowerPosition", m_powerPosition->currentData().toString());
        m_settings->sync();

        QString previewBackground = m_backgroundPath;
        if (m_backgroundChanged && m_clearBackground) previewBackground.clear();
        else if (m_backgroundChanged && !backgroundTemp.isEmpty())
            previewBackground = m_esp + "/EFI/visor/backgrounds/alternix-wallpaper.png";

        QString iconBase;
        if (!packSource.isEmpty())
            iconBase = packSource;
        else if (m_iconPackChanged)
            iconBase = m_esp + "/EFI/visor/icons";
        else
            iconBase = m_iconPackPath.isEmpty() ? m_esp + "/EFI/visor/icons" : m_iconPackPath;

        QString linuxIcon = iconBase + "/linux.png";
        QString recoveryIcon = QFileInfo(iconBase + "/recovery.png").isFile()
            ? iconBase + "/recovery.png" : linuxIcon;
        if (!QFileInfo(linuxIcon).isFile()) linuxIcon = m_esp + "/EFI/visor/icons/linux.png";
        if (!QFileInfo(recoveryIcon).isFile()) recoveryIcon = linuxIcon;

        m_status->setText("Bootloader settings saved. The full-screen preview will close automatically after five seconds.");
        auto *preview = new VisorPreview(previewBackground, linuxIcon, recoveryIcon,
                                         m_textColour, m_titleSize->value(),
                                         m_nameSize->value(),
                                         m_powerPosition->currentData().toString(), this);
        preview->startPreview();
        m_backgroundChanged = false;
        m_clearBackground = false;
        m_iconPackChanged = false;
    }
};

class SbcBootloaderPage final : public QWidget
{
public:
    explicit SbcBootloaderPage(QStackedWidget *stack, QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setStyleSheet(QString("background:%1; color:white; font-family:Sans;").arg(BG));
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(28, 24, 28, 24);
        root->setSpacing(18);

        auto *title = new QLabel("Bootloader — SBC");
        title->setAlignment(Qt::AlignCenter);
        title->setStyleSheet("font-size:38px; font-weight:bold; color:white;");
        root->addWidget(title);

        auto *info = new QFrame;
        info->setStyleSheet(QString("background:%1; border-radius:24px;").arg(CARD));
        auto *layout = new QVBoxLayout(info);
        layout->setContentsMargins(22, 20, 22, 20);
        layout->setSpacing(12);

        auto addLine = [layout](const QString &heading, const QString &value) {
            auto *label = new QLabel("<b>" + heading.toHtmlEscaped() +
                                     "</b><br>" + value.toHtmlEscaped());
            label->setWordWrap(true);
            label->setTextFormat(Qt::RichText);
            label->setStyleSheet("font-size:19px; color:#dddddd;");
            layout->addWidget(label);
        };

        addLine("Detected board", sbcModel());
        addLine("CPU architecture", QSysInfo::currentCpuArchitecture());
        addLine("Boot firmware", "This device uses its board firmware rather than the x86 UEFI Bootloader interface.");

        QFile config("/boot/firmware/config.txt");
        if (!config.exists()) config.setFileName("/boot/config.txt");
        addLine("Boot configuration",
                config.exists() ? config.fileName() :
                "No Raspberry Pi config.txt was found at /boot/firmware/config.txt or /boot/config.txt.");

        QProcess eeprom;
        eeprom.start("which", {"rpi-eeprom-config"});
        const bool hasEepromTool = eeprom.waitForFinished(1500) && eeprom.exitCode() == 0;
        addLine("Raspberry Pi EEPROM utility",
                hasEepromTool ? "rpi-eeprom-config is installed." :
                                "rpi-eeprom-config is not installed on this system.");

        auto *note = new QLabel(
            "SBC boot firmware is not interchangeable with a PC's UEFI ESP. "
            "For Raspberry Pi CM4-class boards, boot order and EEPROM settings are "
            "managed by Raspberry Pi EEPROM configuration; this page keeps those "
            "settings separate from the x86_64 appearance editor so PC-only EFI "
            "options are never shown on an SBC.");
        note->setWordWrap(true);
        note->setStyleSheet("font-size:18px; color:#bbbbbb; background:#3a3a3a;"
                            " border-radius:18px; padding:16px;");
        root->addWidget(note);
        root->addWidget(info, 1);

        auto *back = new QPushButton("❮");
        back->setStyleSheet(buttonStyle());
        back->setFixedSize(120, 58);
        QObject::connect(back, &QPushButton::clicked, this, [stack]() {
            if (stack) stack->setCurrentIndex(0);
        });
        root->addWidget(back, 0, Qt::AlignLeft);
    }
};

} // namespace

extern "C" QWidget *make_page(QStackedWidget *stack)
{
    return isSbcHardware() ? static_cast<QWidget*>(new SbcBootloaderPage(stack))
                           : static_cast<QWidget*>(new VisorSettingsPage(stack));
}

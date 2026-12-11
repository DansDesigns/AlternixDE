#include <iostream>
#include <vector>
#include <string>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <linux/input.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <cstdlib>
#include <pwd.h>
#include <grp.h>
#include <errno.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
#include <stdint.h>
#include <sys/file.h>

// Keep the established x86_64 ACPI Power Button reader independent from the
// newer GPIO/SoC input-device handling used by ARM boards. The generic override
// exists only to allow both paths to be syntax-checked on an x86_64 build host.
#if defined(__x86_64__) && !defined(OSM_POWERD_FORCE_GENERIC_INPUT)
#define OSM_POWERD_LEGACY_X86_INPUT 1
#else
#define OSM_POWERD_LEGACY_X86_INPUT 0
#endif

static const int MAX_EVENTS = 32;

struct MonitoredDevice {
    int fd;
    std::string path;
    std::string name;
    bool grabbed;
};

// Read the input device name
std::string getDeviceName(int fd) {
    char name[256] = {0};
    if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) < 0)
        return "";
    return std::string(name);
}

// Check if the device supports KEY_POWER
bool deviceHasPowerKey(int fd) {
    unsigned long bitmask[KEY_MAX / (8 * sizeof(long)) + 1];
    memset(bitmask, 0, sizeof(bitmask));

    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bitmask)), bitmask) < 0)
        return false;

    int idx   = KEY_POWER / (8 * sizeof(long));
    int shift = KEY_POWER % (8 * sizeof(long));

    return (bitmask[idx] & (1UL << shift)) != 0;
}

// Trim trailing whitespace/nulls and lowercase, for robust name matching.
// Some drivers (older baytrail_button, OEM firmware variants) pad or vary
// the case of the device name string.
static std::string normalizeName(const std::string &raw) {
    std::string s = raw;
    while (!s.empty() && (s.back() == '\0' || isspace((unsigned char)s.back())))
        s.pop_back();
    for (char &c : s) c = tolower((unsigned char)c);
    return s;
}

// Devices known to falsely advertise KEY_POWER support without being a real
// physical power button — e.g. Intel's "Virtual Buttons" HID sensor device,
// which some platforms (including F10 handling on certain laptops) expose.
// DO NOT add "power button" variants here — this is a blocklist, not an
// allowlist, specifically so GPIO-based power buttons (soc_button_array /
// baytrail_button, used on Bay Trail / Cherry Trail tablets like the HP
// ElitePad, which don't use the classic ACPI PWRB device) are still grabbed
// even though their exact name string can vary by platform/firmware.
static bool isBlockedPowerDevice(const std::string &normalizedName) {
    static const std::vector<std::string> blocklist = {
        "virtual buttons",
        "video bus",
        "sleep button",
        "lid switch",
    };
    for (const auto &b : blocklist) {
        if (normalizedName.find(b) != std::string::npos)
            return true;
    }
    return false;
}

// A dedicated power/volume/rotation-lock button device (soc_button_array,
// ACPI PWRB, etc.) never supports ordinary alphabet keys — it has one or a
// handful of specific buttons and nothing else. A real keyboard obviously
// does support them, even if it also happens to declare KEY_POWER in its
// capability bitmask. Check a handful of common letters/space rather than
// counting total bits, since button-device key counts vary but "does it
// have letters" reliably doesn't.
static bool isLikelyFullKeyboard(int fd) {
    unsigned long bitmask[KEY_MAX / (8 * sizeof(long)) + 1];
    memset(bitmask, 0, sizeof(bitmask));
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bitmask)), bitmask) < 0)
        return false;

    auto hasKey = [&](int code) {
        int idx   = code / (8 * sizeof(long));
        int shift = code % (8 * sizeof(long));
        return (bitmask[idx] & (1UL << shift)) != 0;
    };

    int letterHits = 0;
    for (int k : {KEY_A, KEY_E, KEY_S, KEY_T, KEY_SPACE}) {
        if (hasKey(k)) letterHits++;
    }
    return letterHits >= 3;
}

// Try to find an "active" logged-in user via /run/user/<uid>
uid_t findActiveUserUid() {
    DIR *dir = opendir("/run/user");
    if (!dir)
        return 0;

    uid_t best = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.')
            continue;

        bool numeric = true;
        for (char *p = ent->d_name; *p; ++p) {
            if (!isdigit(static_cast<unsigned char>(*p))) {
                numeric = false;
                break;
            }
        }
        if (!numeric)
            continue;

        char *end = nullptr;
        long val = strtol(ent->d_name, &end, 10);
        if (!end || *end != '\0')
            continue;

        if (val >= 1000 && (uid_t)val > best) {
            best = (uid_t)val;
        }
    }

    closedir(dir);
    return best;  // 0 if none found
}

// Decide which user to run osm-power as; returns passwd* or nullptr
passwd* getTargetUserPw() {
    // 1) explicit override
    const char *envUser = std::getenv("OSM_USER");
    if (envUser && envUser[0] != '\0') {
        passwd *pw = getpwnam(envUser);
        if (pw) {
            std::cerr << "osm-powerd: using OSM_USER=" << envUser << "\n";
            return pw;
        }
        std::cerr << "osm-powerd: OSM_USER=" << envUser
                  << " not found in passwd, ignoring\n";
    }

    // 2) sudo user (when started with sudo)
    const char *sudoUser = std::getenv("SUDO_USER");
    if (sudoUser && sudoUser[0] != '\0') {
        passwd *pw = getpwnam(sudoUser);
        if (pw) {
            std::cerr << "osm-powerd: using SUDO_USER=" << sudoUser << "\n";
            return pw;
        }
    }

    // 3) When the listener is already running as an ordinary desktop user,
    // keep that identity. An unprivileged process cannot switch to another
    // active UID, and doing so would also detach the menu from this X session.
    if (getuid() >= 1000) {
        passwd *pw = getpwuid(getuid());
        if (pw) {
            std::cerr << "osm-powerd: using listener user=" << pw->pw_name << "\n";
            return pw;
        }
    }

    // 4) try to infer from /run/user/<uid> (for privileged/manual launches)
    uid_t active = findActiveUserUid();
    if (active != 0) {
        passwd *pw = getpwuid(active);
        if (pw) {
            std::cerr << "osm-powerd: using active /run/user uid="
                      << active << " (" << pw->pw_name << ")\n";
            return pw;
        }
    }

    // 5) fallback to current USER env
    const char *userEnv = std::getenv("USER");
    if (userEnv && userEnv[0] != '\0') {
        passwd *pw = getpwnam(userEnv);
        if (pw) {
            std::cerr << "osm-powerd: fallback USER=" << userEnv << "\n";
            return pw;
        }
    }

    // 6) last resort: root
    passwd *rootPw = getpwnam("root");
    if (!rootPw) {
        std::cerr << "osm-powerd: WARNING: cannot find any user, including root\n";
    } else {
        std::cerr << "osm-powerd: WARNING: falling back to root\n";
    }
    return rootPw;
}

// Run osm-power as the target user (drop privileges in the child)
void run_osm_power_as_user() {
    passwd *pw = getTargetUserPw();
    if (!pw) {
        std::cerr << "osm-powerd: no valid target user, not starting osm-power\n";
        _exit(1);
    }

    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid;

    std::cerr << "osm-powerd: dropping to user "
              << pw->pw_name << " (uid=" << uid
              << ", gid=" << gid << ")\n";

    // Fix environment to look like that user
    setenv("HOME", pw->pw_dir, 1);
    setenv("USER", pw->pw_name, 1);
    setenv("LOGNAME", pw->pw_name, 1);

    // XDG_RUNTIME_DIR usually /run/user/<uid>
    {
        std::string xdg = "/run/user/" + std::to_string(uid);
        setenv("XDG_RUNTIME_DIR", xdg.c_str(), 1);
    }

    // The x86_64 installer intentionally installs osm-powerd setuid-root so
    // it can read the ACPI Power Button event device. In that case getuid()
    // still reports the desktop user while geteuid() is root. Drop effective
    // root privileges in the child before launching the Qt UI. ARM builds run
    // as the desktop user and simply keep their current UID.
    if (geteuid() == 0) {
        if (initgroups(pw->pw_name, gid) != 0) {
            perror("initgroups");
            _exit(1);
        }
        if (setgid(gid) != 0) {
            perror("setgid");
            _exit(1);
        }
        if (setuid(uid) != 0) {
            perror("setuid");
            _exit(1);
        }
    } else if (getuid() != uid) {
        std::cerr << "osm-powerd: refusing to launch osm-power as a different user "
                  << "without privilege to switch UIDs\n";
        _exit(1);
    }

    // At this point, getuid() should be the user; env has HOME/USER set.
    execlp("osm-power", "osm-power", (char*)nullptr);
    perror("execlp osm-power");
    _exit(1);
}

// Reap exited osm-power children. Each power-button press forks, and without
// this every press leaves a zombie in the process table for the lifetime of
// the daemon. A real handler is used rather than signal(SIGCHLD, SIG_IGN)
// because SIG_IGN for SIGCHLD *is* inherited across execve() — it would be
// carried into osm-power and break its own waitpid()/QProcess handling —
// whereas an installed handler is reset to SIG_DFL by exec automatically.
// waitpid() is async-signal-safe; errno is saved and restored so that an
// interrupted syscall in the main loop still sees its own error value.
static void reapChildren(int) {
    int savedErrno = errno;
    while (waitpid(-1, nullptr, WNOHANG) > 0) {
        // keep reaping until no more exited children remain
    }
    errno = savedErrno;
}

#if !OSM_POWERD_LEGACY_X86_INPUT
// Keep a single listener alive for this desktop user's session on ARM. Qtile
// may run startup_once hooks again after a WM restart; flock prevents a second
// copy from grabbing the same GPIO input or opening duplicate menus.
static int acquireInstanceLock() {
    std::string path;
    const char *runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    if (runtimeDir && runtimeDir[0] == '/') {
        path = std::string(runtimeDir) + "/osm-powerd.lock";
    } else {
        path = "/tmp/osm-powerd-" + std::to_string(getuid()) + ".lock";
    }

    int fd = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        perror("osm-powerd: cannot open instance lock");
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        close(fd);
        if (errno == EWOULDBLOCK || errno == EAGAIN)
            std::cout << "osm-powerd: another listener is already running; exiting.\n";
        else
            perror("osm-powerd: cannot lock instance file");
        return -1;
    }
    return fd; // Keep this descriptor open for the lifetime of the listener.
}
#endif // !OSM_POWERD_LEGACY_X86_INPUT

#if !OSM_POWERD_LEGACY_X86_INPUT
// CLOCK_BOOTTIME advances during suspend; CLOCK_MONOTONIC does not. Their
// difference therefore jumps when the machine resumes. The first KEY_POWER
// delivered after that jump is the wake gesture itself, not a request to open
// the power menu. Suppress it so the lockscreen remains in front for auth.
static bool getSuspendOffset(int64_t &offsetNs, int64_t &bootNs) {
    struct timespec boot{}, mono{};
    if (clock_gettime(CLOCK_BOOTTIME, &boot) < 0 ||
        clock_gettime(CLOCK_MONOTONIC, &mono) < 0)
        return false;
    bootNs = static_cast<int64_t>(boot.tv_sec) * 1000000000LL + boot.tv_nsec;
    const int64_t monoNs = static_cast<int64_t>(mono.tv_sec) * 1000000000LL + mono.tv_nsec;
    offsetNs = bootNs - monoNs;
    return true;
}
#endif // !OSM_POWERD_LEGACY_X86_INPUT

int main() {
#if !OSM_POWERD_LEGACY_X86_INPUT
    // ARM/CM4 listener: run as the desktop user and suppress the wake press
    // after resume so the lockscreen remains in front for authentication.
    const int instanceLockFd = acquireInstanceLock();
    if (instanceLockFd < 0)
        return 0;

    int64_t lastSuspendOffsetNs = 0;
    int64_t bootNowNs = 0;
    if (!getSuspendOffset(lastSuspendOffsetNs, bootNowNs)) {
        std::cerr << "osm-powerd: CLOCK_BOOTTIME/CLOCK_MONOTONIC unavailable; "
                     "resume-event filtering is disabled.\n";
    }
    int64_t suppressPowerUntilBootNs = 0;
#endif

    std::vector<MonitoredDevice> devices;

    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = reapChildren;
        sigemptyset(&sa.sa_mask);
        // SA_RESTART so a press arriving mid-read() doesn't surface as EINTR;
        // SA_NOCLDSTOP so we're only woken for actual child exits.
        sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
        if (sigaction(SIGCHLD, &sa, nullptr) < 0) {
            perror("sigaction SIGCHLD");
        }
    }

    // Scan event0..event39
    for (int i = 0; i < 40; i++) {
        std::string path = "/dev/input/event" + std::to_string(i);
        int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;

        std::string name = getDeviceName(fd);
        std::string normName = normalizeName(name);
        bool hasPowerKey = deviceHasPowerKey(fd);
        bool isPowerName = (normName.find("power button") != std::string::npos);

        // DIAGNOSTIC — DO NOT REMOVE. Prints every input device scanned,
        // not just the ones we decide to monitor, so a mismatch on new
        // hardware (e.g. a differently-named GPIO power button) is visible
        // in the console/log instead of failing completely silently.
        std::cerr << "osm-powerd: scanned " << path
                   << " name=\"" << name << "\""
                   << " hasPowerKey=" << (hasPowerKey ? "yes" : "no")
                   << "\n";

        bool monitor = false;
        bool grab    = false;

#if OSM_POWERD_LEGACY_X86_INPUT
        // Historical x86_64 behaviour: select the dedicated ACPI device by its
        // "Power Button" name and exclusively grab that device. This avoids
        // confusing KEY_POWER bits advertised by the Miix 520's full keyboard
        // with the tablet's own physical power switch.
        monitor = isPowerName;
        grab = isPowerName;
#else
        // ARM/SoC boards may expose GPIO keys under names other than "Power
        // Button" (for example gpio-keys or soc_button_array), so monitor any
        // KEY_POWER-capable input but never grab a full keyboard or known
        // virtual/lid/sleep devices.
        if (hasPowerKey || isPowerName)
            monitor = true;

        if (hasPowerKey && !isBlockedPowerDevice(normName) &&
            !isLikelyFullKeyboard(fd)) {
            grab = true;
        }
#endif

        if (!monitor) {
            close(fd);
            continue;
        }

        if (grab) {
            if (ioctl(fd, EVIOCGRAB, 1) < 0) {
                perror("EVIOCGRAB failed");
                grab = false;
            } else {
                std::cout << "Exclusively grabbing: " << path
                          << " (" << name << ")\n";
            }
        } else {
            std::cout << "Listening (no grab): " << path
                      << " (" << name << ")\n";
        }

        devices.push_back({fd, path, name, grab});
    }

    if (devices.empty()) {
        std::cerr << "No POWER BUTTON devices detected.\n";
        return 1;
    }

    // Setup epoll
    int epfd = epoll_create1(0);
    if (epfd < 0) {
        perror("epoll_create1");
        return 1;
    }

    for (const auto &dev : devices) {
        struct epoll_event ev;
        ev.events = EPOLLIN;
        ev.data.fd = dev.fd;
        if (epoll_ctl(epfd, EPOLL_CTL_ADD, dev.fd, &ev) < 0) {
            perror("epoll_ctl");
        }
    }

    struct epoll_event events[MAX_EVENTS];

    // Unregister and close a device node that has gone away. The entry is
    // marked dead (fd = -1) rather than erased so that any MonitoredDevice*
    // taken elsewhere in the loop stays valid.
    auto dropDevice = [&](int deadFd, const char *why) {
        for (auto &d : devices) {
            if (d.fd == deadFd) {
                std::cerr << "osm-powerd: dropping " << d.path
                          << " (" << d.name << "): " << why << "\n";
                d.fd = -1;
            }
        }
        epoll_ctl(epfd, EPOLL_CTL_DEL, deadFd, nullptr);
        close(deadFd);
    };

    auto liveDeviceCount = [&]() {
        int live = 0;
        for (const auto &d : devices)
            if (d.fd >= 0) live++;
        return live;
    };

    while (true) {
        int n = epoll_wait(epfd, events, MAX_EVENTS, -1);
        if (n < 0) {
            // EINTR is normal (signal delivery) and must be retried, but any
            // other error is persistent — the original unconditional
            // `continue` here turned e.g. EBADF into an unbreakable tight
            // loop at 100% CPU.
            if (errno == EINTR)
                continue;
            perror("epoll_wait");
            break;
        }

        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;

            // DEAD-DEVICE HANDLING — DO NOT REMOVE.
            // epoll reports EPOLLERR/EPOLLHUP regardless of the event mask
            // requested at registration time. When an input device
            // disappears (detachable keyboard undocked, USB/HID device lost
            // over suspend/resume, or udev re-creating a node during boot
            // after we've already opened the original) its fd is left
            // permanently "ready". read() then fails instantly with ENODEV,
            // so without this check epoll_wait returns immediately on every
            // iteration for the rest of the process's life and pins a core
            // at 100% CPU with no events ever being delivered.
            if (events[i].events & (EPOLLERR | EPOLLHUP)) {
                dropDevice(fd, "device removed (EPOLLERR/EPOLLHUP)");
                continue;
            }

            struct input_event ev;
            ssize_t r;

            while ((r = read(fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
#if OSM_POWERD_LEGACY_X86_INPUT
                // Historical x86_64 handling: accept both an initial press and
                // a key-repeat event from the dedicated ACPI Power Button node.
                const bool powerPressed = ev.type == EV_KEY &&
                                          ev.code == KEY_POWER &&
                                          ev.value != 0;
#else
                // ARM/CM4 handling: only the initial press is actionable.
                const bool powerPressed = ev.type == EV_KEY &&
                                          ev.code == KEY_POWER &&
                                          ev.value == 1;
#endif
                if (powerPressed) {
#if !OSM_POWERD_LEGACY_X86_INPUT
                    int64_t currentSuspendOffsetNs = 0;
                    if (getSuspendOffset(currentSuspendOffsetNs, bootNowNs)) {
                        // A 250 ms offset jump is well above normal clock
                        // drift and indicates that this event arrived after
                        // the system resumed from a suspend state.
                        if (currentSuspendOffsetNs > lastSuspendOffsetNs + 250000000LL) {
                            suppressPowerUntilBootNs = bootNowNs + 2000000000LL;
                            std::cout << "osm-powerd: resume detected; ignoring the "
                                         "wake-button event to preserve the lockscreen.\n";
                        }
                        if (currentSuspendOffsetNs > lastSuspendOffsetNs)
                            lastSuspendOffsetNs = currentSuspendOffsetNs;
                    }
                    if (suppressPowerUntilBootNs != 0 &&
                        bootNowNs < suppressPowerUntilBootNs) {
                        std::cout << "osm-powerd: ignored KEY_POWER during resume window.\n";
                        continue;
                    }
#endif

                    // Find which device this fd belongs to
                    const MonitoredDevice *src = nullptr;
                    for (const auto &d : devices) {
                        if (d.fd == fd) {
                            src = &d;
                            break;
                        }
                    }

                    if (src) {
                        std::cout << "POWER BUTTON PRESSED from "
                                  << src->path << " (" << src->name << ")"
                                  << (src->grabbed ? " [grabbed]" : " [no grab]")
                                  << std::endl;
                    } else {
                        std::cout << "POWER BUTTON PRESSED from unknown fd "
                                  << fd << std::endl;
                    }

                    // ⚠ Only trigger osm-power if this event came from the
                    // grabbed real "Power Button" device. This prevents Intel
                    // Virtual Buttons / F10 from acting as a power key.
                    if (src && src->grabbed) {
                        if (fork() == 0) {
                            run_osm_power_as_user();
                        }
                    }
                }
            }

            // EAGAIN simply means the non-blocking queue is drained, which is
            // the normal way out of the loop above. Anything else (ENODEV in
            // particular) means the node is gone and must be dropped, for the
            // same busy-loop reason as the EPOLLHUP case. A zero-length read
            // is likewise treated as a dead node rather than being ignored,
            // since it would otherwise leave the fd readable forever.
            if (r == 0) {
                dropDevice(fd, "unexpected EOF on device node");
            } else if (r < 0 && errno != EAGAIN && errno != EINTR) {
                dropDevice(fd, strerror(errno));
            }
        }

        if (liveDeviceCount() == 0) {
            std::cerr << "osm-powerd: all monitored input devices have gone "
                         "away, exiting\n";
            return 1;
        }
    }

    return 0;
}

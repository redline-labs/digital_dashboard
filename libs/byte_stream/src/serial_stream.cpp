// SPDX-License-Identifier: GPL-3.0-or-later

#include "byte_stream/serial_stream.h"

#include <spdlog/spdlog.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <string>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <utility>

#ifdef __APPLE__
// macOS's termios stops at B230400. Anything above it is set by ioctl AFTER
// tcsetattr, which is the documented way and the only way -- there are no
// B460800 or B921600 constants to pass to cfsetspeed. Getting this wrong is
// silent: the port opens, runs at the last rate that WAS representable, and
// receives nothing but checksum errors.
#include <IOKit/serial/ioss.h>
#endif

namespace byte_stream
{
namespace
{

struct BaudEntry
{
    unsigned baud;
    speed_t speed;
};

// The rates this library will open a port at. `speed` is the termios constant
// where one exists. Above B230400 macOS has none, so those rows carry
// kNeedsIoctl and are applied with IOSSIOSPEED after tcsetattr. Rates with
// neither are absent rather than silently approximated.
constexpr speed_t kNeedsIoctl = static_cast<speed_t>(-1);

constexpr std::array<BaudEntry, 10> kBaudTable {{
    { 2400, B2400 },
    { 4800, B4800 },
    { 9600, B9600 },
    { 19200, B19200 },
    { 38400, B38400 },
    { 57600, B57600 },
    { 115200, B115200 },
    { 230400, B230400 },
#ifdef B460800
    { 460800, B460800 },
#else
    { 460800, kNeedsIoctl },
#endif
#ifdef B921600
    { 921600, B921600 },
#else
    { 921600, kNeedsIoctl },
#endif
}};

const BaudEntry* findBaud(unsigned baud)
{
    for (const BaudEntry& entry : kBaudTable)
    {
        if (entry.baud == baud)
        {
            return &entry;
        }
    }
    return nullptr;
}

std::unexpected<Error> open_failed(std::string message, int code = 0)
{
    return std::unexpected(Error { Error::Kind::ConnectFailed, std::move(message), code });
}

std::unexpected<Error> invalid_argument(std::string message)
{
    return std::unexpected(Error { Error::Kind::InvalidArgument, std::move(message), 0 });
}

std::unexpected<Error> unsupported_baud(unsigned baud)
{
    std::string supported;
    for (const BaudEntry& entry : kBaudTable)
    {
        supported += (supported.empty() ? "" : ", ") + std::to_string(entry.baud);
    }
    return invalid_argument("unsupported baud rate " + std::to_string(baud) +
                            "; supported: " + supported);
}

// Raw 8N1 at `baud`, on a port just opened or already in use.
Result<void> configure(int fd, const std::string& path, const BaudEntry& baud)
{
    struct termios tty {};
    if (::tcgetattr(fd, &tty) != 0)
    {
        const int saved = errno;
        // A descriptor that opened but is not a tty is nearly always a path
        // typo that landed on a regular file, which would otherwise present as
        // a device that never says anything.
        return open_failed(path + " is not a serial port", saved);
    }

    // Raw mode: no canonical buffering, no echo, no CR/LF translation, no
    // parity or flow control fiddling with the bytes. See the header comment.
    ::cfmakeraw(&tty);

    // For a rate with a termios constant this is the whole story. For one
    // without, a representable placeholder goes in now and the real rate is
    // applied by ioctl after tcsetattr -- IOSSIOSPEED operates on a port that
    // is already configured.
    const speed_t placeholder = (baud.speed == kNeedsIoctl) ? B115200 : baud.speed;

    if (::cfsetispeed(&tty, placeholder) != 0 || ::cfsetospeed(&tty, placeholder) != 0)
    {
        const int saved = errno;
        return open_failed("cannot set baud rate on " + path, saved);
    }

    // 8N1, no hardware or software flow control. Nothing here uses any: asserting
    // RTS/CTS against a device that does not drive them stalls the port
    // forever, and XON/XOFF would eat payload bytes 0x11 and 0x13.
    tty.c_cflag &= ~static_cast<tcflag_t>(PARENB | CSTOPB | CSIZE);
    tty.c_cflag |= static_cast<tcflag_t>(CS8);
    tty.c_cflag &= ~static_cast<tcflag_t>(CRTSCTS);
    tty.c_cflag |= static_cast<tcflag_t>(CREAD | CLOCAL);
    tty.c_iflag &= ~static_cast<tcflag_t>(IXON | IXOFF | IXANY);

    // poll() does the waiting, so termios must not. See the header comment.
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    if (::tcsetattr(fd, TCSANOW, &tty) != 0)
    {
        const int saved = errno;
        return open_failed("cannot configure " + path, saved);
    }

    if (baud.speed == kNeedsIoctl)
    {
#ifdef __APPLE__
        speed_t rate = baud.baud;
        if (::ioctl(fd, IOSSIOSPEED, &rate) == -1)
        {
            const int saved = errno;
            return open_failed("cannot set " + std::to_string(baud.baud) + " baud on " + path,
                               saved);
        }
#else
        // Reached only if a platform has neither the constant nor the ioctl.
        // Refused rather than silently left at the placeholder, because a port
        // running at the wrong rate receives nothing but checksum errors.
        return invalid_argument(std::to_string(baud.baud) +
                                " baud is not settable on this platform");
#endif
    }

    // Anything the driver buffered before we configured it was read under the
    // old settings and cannot be trusted.
    ::tcflush(fd, TCIOFLUSH);

    return {};
}

// A ByteStream over a descriptor this library did not open. Used by the tests
// to drive a pty, and deliberately not exposed as a way to hand SerialStream a
// socket -- the termios setup is half of what SerialStream is for.
class AdoptedFd final : public ByteStream
{
  public:
    AdoptedFd(int fd, std::string label) : mFd(fd), mLabel(std::move(label)) {}

    ~AdoptedFd() override { close(); }

    bool sendAll(std::span<const std::uint8_t> data) override;
    ssize_t recvSome(std::span<std::uint8_t> out, unsigned timeoutMs) override;
    bool isOpen() const override { return mFd >= 0; }

    void close() override
    {
        if (mFd >= 0)
        {
            ::close(mFd);
            mFd = -1;
        }
    }

  private:
    int mFd { -1 };
    std::string mLabel;
};

// The write loop both implementations share. A serial port at 115200 accepts
// about eleven bytes per millisecond, so a long write genuinely does come back
// short, and a caller that treated one write() as the whole message would
// truncate commands under load.
bool writeAll(int fd, std::span<const std::uint8_t> data, const std::string& what)
{
    std::size_t sent = 0;
    while (sent < data.size())
    {
        const ssize_t n = ::write(fd, data.data() + sent, data.size() - sent);

        if (n > 0)
        {
            sent += static_cast<std::size_t>(n);
            continue;
        }

        if (n < 0 && (errno == EINTR))
        {
            continue;
        }

        // EAGAIN and EWOULDBLOCK may be the same value and are on Linux and
        // macOS, which makes the portable two-value test look like a mistake to
        // -Wlogical-op. The test is deliberate -- POSIX allows them to differ --
        // so guard it rather than drop a term that another platform needs.
#if EAGAIN == EWOULDBLOCK
        if (n < 0 && errno == EAGAIN)
#else
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
#endif
        {
            // The driver's buffer is full. Wait for room rather than spinning
            // or failing: at a low baud rate this is ordinary.
            struct pollfd pfd { fd, POLLOUT, 0 };
            const int ready = ::poll(&pfd, 1, 1000);
            if (ready > 0)
            {
                continue;
            }
            SPDLOG_WARN("serial: {} write stalled with {} of {} bytes sent", what, sent,
                        data.size());
            return false;
        }

        SPDLOG_WARN("serial: {} write failed: {}", what, std::strerror(errno));
        return false;
    }

    return true;
}

ssize_t readSome(int fd, std::span<std::uint8_t> out, unsigned timeoutMs, const std::string& what)
{
    struct pollfd pfd { fd, POLLIN, 0 };
    const int ready = ::poll(&pfd, 1, static_cast<int>(timeoutMs));

    if (ready == 0)
    {
        return 0;
    }

    if (ready < 0)
    {
        if (errno == EINTR)
        {
            // A signal, not a failure. Reported as a timeout so a caller's
            // poll loop simply comes round again -- which is what makes
            // SIGINT-driven shutdown work without a special case here.
            return 0;
        }
        SPDLOG_WARN("serial: {} poll failed: {}", what, std::strerror(errno));
        return -1;
    }

    // POLLHUP on a serial port means the adapter was unplugged. There may
    // still be buffered bytes behind it, so it is not handled before the read:
    // the read returning 0 is what settles it.
    const ssize_t n = ::read(fd, out.data(), out.size());

    if (n > 0)
    {
        return n;
    }

    if (n == 0)
    {
        // End of file on a tty means the other side is gone. Distinct from the
        // timeout above, and the distinction is what stops a reader thread
        // spinning on a dead port.
        return -1;
    }

#if EAGAIN == EWOULDBLOCK
    if (errno == EINTR || errno == EAGAIN)
#else
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
#endif
    {
        return 0;
    }

    SPDLOG_WARN("serial: {} read failed: {}", what, std::strerror(errno));
    return -1;
}

bool AdoptedFd::sendAll(std::span<const std::uint8_t> data)
{
    return mFd >= 0 && writeAll(mFd, data, mLabel);
}

ssize_t AdoptedFd::recvSome(std::span<std::uint8_t> out, unsigned timeoutMs)
{
    if (mFd < 0)
    {
        return -1;
    }
    return readSome(mFd, out, timeoutMs, mLabel);
}

} // namespace

bool is_supported_baud(unsigned baud)
{
    return findBaud(baud) != nullptr;
}

SerialStream::SerialStream(int fd, std::string path) : mFd(fd), mPath(std::move(path)) {}

SerialStream::~SerialStream()
{
    close();
}

Result<std::unique_ptr<SerialStream>> SerialStream::open(const std::string& path, Options options)
{
    const BaudEntry* baud = findBaud(options.baud);
    if (baud == nullptr)
    {
        return unsupported_baud(options.baud);
    }

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(options.openTimeoutMs);

    int fd = -1;
    int lastErrno = 0;

    // Retry until the deadline. A USB-serial adapter that was just plugged in
    // exists in /dev a moment before it is ready, and failing on the first
    // ENOENT would turn an ordinary plug-in into a full reopen cycle.
    while (true)
    {
        fd = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd >= 0)
        {
            break;
        }

        lastErrno = errno;

        if (std::chrono::steady_clock::now() >= deadline)
        {
            if (lastErrno == ENOENT)
            {
                return std::unexpected(
                    Error { Error::Kind::NotFound, path + " does not exist", lastErrno });
            }
            return open_failed("cannot open " + path, lastErrno);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (const Result<void> configured = configure(fd, path, *baud); !configured)
    {
        ::close(fd);
        return std::unexpected(configured.error());
    }

    SPDLOG_INFO("serial: opened {} at {} baud", path, options.baud);

    return std::unique_ptr<SerialStream>(new SerialStream(fd, path));
}

bool SerialStream::sendAll(std::span<const std::uint8_t> data)
{
    return mFd >= 0 && writeAll(mFd, data, mPath);
}

ssize_t SerialStream::recvSome(std::span<std::uint8_t> out, unsigned timeoutMs)
{
    if (mFd < 0)
    {
        return -1;
    }
    return readSome(mFd, out, timeoutMs, mPath);
}

bool SerialStream::isOpen() const
{
    return mFd >= 0;
}

Result<void> SerialStream::setBaud(unsigned baud)
{
    const BaudEntry* entry = findBaud(baud);
    if (entry == nullptr)
    {
        return unsupported_baud(baud);
    }
    if (mFd < 0)
    {
        return std::unexpected(Error { Error::Kind::Io, mPath + " is closed", 0 });
    }
    return configure(mFd, mPath, *entry);
}

void SerialStream::flush()
{
    if (mFd >= 0)
    {
        ::tcflush(mFd, TCIOFLUSH);
    }
}

void SerialStream::close()
{
    if (mFd >= 0)
    {
        ::close(mFd);
        mFd = -1;
    }
}

std::unique_ptr<ByteStream> adopt_fd(int fd, std::string label)
{
    return std::make_unique<AdoptedFd>(fd, std::move(label));
}

} // namespace byte_stream

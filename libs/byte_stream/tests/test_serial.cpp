// SPDX-License-Identifier: GPL-3.0-or-later
//
// A serial port on a pty: a real tty, so the termios setup runs for real. What a
// pty cannot show is the line itself -- it carries bytes at any rate -- so the
// rate is checked as what the driver was told.

#include "byte_stream/serial_stream.h"

#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace
{

using byte_stream::Error;
using byte_stream::SerialStream;

int failures = 0;

void expect(bool condition, const std::string& what)
{
    if (!condition)
    {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

speed_t speedOf(const SerialStream& port)
{
    termios tty{};
    ::tcgetattr(port.fd(), &tty);
    return ::cfgetospeed(&tty);
}

void refusals()
{
    const auto odd = SerialStream::open("/dev/null", {.baud = 123456, .openTimeoutMs = 100});
    expect(!odd && odd.error().kind == Error::Kind::InvalidArgument, "an unsupported rate is InvalidArgument");

    expect(byte_stream::is_supported_baud(2400) && byte_stream::is_supported_baud(115200), "2400 and 115200 are supported");
    // No termios constant on macOS, applied by ioctl there: asserted everywhere, so that a platform where neither works
    // fails here rather than opening a port at the wrong rate.
    expect(byte_stream::is_supported_baud(921600), "and so is 921600");
    expect(!byte_stream::is_supported_baud(123456), "123456 is not");

    const auto missing = SerialStream::open("/dev/definitely-not-a-serial-port", {.baud = 115200, .openTimeoutMs = 100});
    expect(!missing && missing.error().kind == Error::Kind::NotFound, "a missing device node is NotFound");

    const auto not_a_tty = SerialStream::open("/dev/null", {.baud = 115200, .openTimeoutMs = 100});
    expect(!not_a_tty && not_a_tty.error().kind == Error::Kind::ConnectFailed, "a path that is no tty is refused");
}

void onAPty()
{
    const int far = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (far < 0 || ::grantpt(far) != 0 || ::unlockpt(far) != 0)
    {
        expect(false, "a pty could be made");
        return;
    }
    auto port = SerialStream::open(::ptsname(far), {.baud = 115200, .openTimeoutMs = 100});
    expect(port.has_value(), "the pty opens as a serial port");
    if (!port)
    {
        ::close(far);
        return;
    }
    expect(speedOf(**port) == B115200, "at the rate asked for");

    // The bytes a cooked tty would change or act on.
    const std::array<std::uint8_t, 5> sent{0x0D, 0x0A, 0x11, 0x13, 0x03};
    std::array<std::uint8_t, 16> got{};
    expect((*port)->sendAll(sent), "bytes go out");
    expect(::read(far, got.data(), got.size()) == 5 && std::equal(sent.begin(), sent.end(), got.begin()), "unchanged");
    expect((*port)->recvSome(got, 0) == 0, "nothing to read is 0, and not echoed");

    expect((*port)->setBaud(9600).has_value() && speedOf(**port) == B9600, "setBaud changes the open port's rate");
    const auto odd = (*port)->setBaud(12345);
    expect(!odd && odd.error().kind == Error::Kind::InvalidArgument, "an unsupported one is refused");
    expect(speedOf(**port) == B9600, "and leaves the rate alone");
    expect(::write(far, sent.data(), sent.size()) == 5 && (*port)->recvSome(got, 1000) == 5 &&
               std::equal(sent.begin(), sent.end(), got.begin()),
           "bytes still come in unchanged");

    (*port)->close();
    expect(!(*port)->setBaud(9600).has_value(), "a closed port has no rate to set");
    ::close(far);
}

}  // namespace

int main()
{
    refusals();
    onAPty();
    std::fprintf(stderr, "%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}

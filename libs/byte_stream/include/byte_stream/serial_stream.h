// SPDX-License-Identifier: GPL-3.0-or-later
//
// A ByteStream over a serial port.
//
// termios rather than libusb, so whatever presents as a USB-serial adapter (an
// MTi-600 development kit, the FTDI in a Black Box) works on macOS as well as
// on the vehicle.
//
// Three decisions worth stating, because each one is a bug that does not
// announce itself:
//
//   * RAW MODE, VIA cfmakeraw. A port left in canonical mode buffers until a
//     newline and translates CR to LF on the way through. In a binary protocol a
//     payload byte of 0x0D would be rewritten in transit and the message would
//     fail its checksum, once in every 256 bytes, with nothing in the logs but
//     a resync count.
//
//   * VMIN = 0, VTIME = 0, with poll() doing the waiting. Letting termios time
//     out instead gives a resolution of a tenth of a second and no way to
//     distinguish "nothing yet" from "port gone". poll() gives both.
//
//   * THE PORT IS OPENED O_NONBLOCK, and O_NOCTTY. Without O_NONBLOCK, open()
//     on a serial device blocks until carrier is asserted, which on an adapter
//     with no device behind it is forever and is not interruptible. Without
//     O_NOCTTY the port can become the process's controlling terminal, and a
//     hangup on it then signals the process.

#ifndef BYTE_STREAM_SERIAL_STREAM_H
#define BYTE_STREAM_SERIAL_STREAM_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "byte_stream/byte_stream.h"
#include "byte_stream/error.h"

namespace byte_stream
{

// Whether this build can open a port at `baud`, exactly: a rate the driver
// rounded is a port that receives nothing but garbage.
bool is_supported_baud(unsigned baud);

class SerialStream final : public ByteStream
{
  public:
    struct Options
    {
        unsigned baud { 115200 };

        // Wait this long for the port to appear before giving up. A USB-serial
        // adapter that has just been plugged in can take a moment to
        // enumerate, and failing instantly would turn a normal plug-in into a
        // reopen cycle.
        unsigned openTimeoutMs { 2000 };
    };

    // Opens `path` (/dev/ttyUSB0 on Linux, /dev/cu.usbserial-XXXX on macOS)
    // and puts it in raw mode at the requested baud.
    static Result<std::unique_ptr<SerialStream>> open(const std::string& path, Options options);

    ~SerialStream() override;

    bool sendAll(std::span<const std::uint8_t> data) override;
    ssize_t recvSome(std::span<std::uint8_t> out, unsigned timeoutMs) override;
    bool isOpen() const override;
    void close() override;

    const std::string& path() const { return mPath; }
    int fd() const { return mFd; }

    // Change the rate of the open port, dropping what is buffered. For a device
    // that changes its own mid-conversation: closing and reopening would also
    // drop DTR and RTS, which some boards wire to a reset.
    Result<void> setBaud(unsigned baud);

    // Discard anything the driver has buffered in either direction. For after a
    // device was told to stop talking: the first bytes after its
    // acknowledgement can be the tail of what it was sending.
    void flush();

  private:
    SerialStream(int fd, std::string path);

    int mFd { -1 };
    std::string mPath;
};

// For tests: wrap a file descriptor this class did not open, such as one end
// of a pty pair. Takes ownership.
std::unique_ptr<ByteStream> adopt_fd(int fd, std::string label);

} // namespace byte_stream

#endif // BYTE_STREAM_SERIAL_STREAM_H

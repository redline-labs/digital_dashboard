// SPDX-License-Identifier: GPL-3.0-or-later

#include "can_pcan/pcan_backend.h"

#include "can/dlc.h"
#include "pcan_device.h"

#include <libusb.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>

namespace can::pcan
{
namespace
{

// ============================================================================
// Channel
// ============================================================================

class PcanChannel
    : public Channel
    , public RecordSink
{
public:
    PcanChannel(ChannelId id, std::shared_ptr<PcanDevice> device, uint8_t localChannel,
                const OpenOptions& options)
        : id_(std::move(id))
        , device_(std::move(device))
        , localChannel_(localChannel)
        , bitrate_(options.bitrate)
        , listenOnly_(options.listenOnly)
        , queueDepth_(options.rxQueueDepth)
    {
        description_ = fmt::format("{} channel {}", device_->description(), localChannel_);
        device_->attach(localChannel_, this);
    }

    ~PcanChannel() override
    {
        (void)stop();
        device_->detach(localChannel_);
    }

    const ChannelId& id() const override { return id_; }
    const std::string& description() const override { return description_; }

    // --- configuration ------------------------------------------------------

    Result<void> set_bitrate(const Bitrate& bitrate) override
    {
        // The controller only accepts timing while it is in reset, so a
        // running channel is taken down and brought back up around the change
        // rather than the caller having to know that.
        const bool wasRunning = running_;
        if (wasRunning)
        {
            auto stopped = stop();
            if (!stopped.has_value())
            {
                return stopped;
            }
        }

        auto applied = apply_bitrate(bitrate);
        if (!applied.has_value())
        {
            return applied;
        }
        bitrate_ = bitrate;

        if (wasRunning)
        {
            return start();
        }
        return {};
    }

    Bitrate bitrate() const override { return bitrate_; }
    bool supports_fd() const override { return true; }

    Result<void> set_listen_only(bool listenOnly) override
    {
        listenOnly_ = listenOnly;
        if (running_)
        {
            // The mode is chosen when the controller leaves reset, so this
            // only takes effect on a restart.
            auto stopped = stop();
            if (!stopped.has_value())
            {
                return stopped;
            }
            return start();
        }
        return {};
    }

    bool listen_only() const override { return listenOnly_; }

    ControllerOptions supported_controller_options() const override
    {
        return ControllerOptions {
            .selfAcknowledge = true,
            .classicFramesOnly = true,
            .ignoreBitrateSwitchFrames = true,
            .timestampAtStartOfFrame = true,
            .lowLatencyReceive = true,
        };
    }

    Result<void> set_controller_options(const ControllerOptions& options) override
    {
        if (auto missing = first_unsupported(options, supported_controller_options()))
        {
            return unsupported(fmt::format("{} does not support {}", description_, *missing));
        }
        controllerOptions_ = options;
        SPDLOG_INFO("[pcan] {}: controller options {}", id_.toString(), to_string(options));
        if (running_)
        {
            // Options are sent as the controller leaves reset, like the mode.
            auto stopped = stop();
            if (!stopped.has_value())
            {
                return stopped;
            }
            return start();
        }
        return {};
    }

    ControllerOptions controller_options() const override { return controllerOptions_; }

    // --- lifecycle ----------------------------------------------------------

    Result<void> start() override
    {
        if (running_)
        {
            return {};
        }

        auto applied = apply_bitrate(bitrate_);
        if (!applied.has_value())
        {
            return applied;
        }

        // One transfer per group: the filter alone fills a command buffer,
        // and a group cut across transfers is not taken (pucan.h).
        for (auto& group : build_start_groups(localChannel_, listenOnly_, controllerOptions_))
        {
            auto sent = device_->send_commands(std::move(group));
            if (!sent.has_value())
            {
                return sent;
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            statistics_.state = BusState::ErrorActive;
            statistics_.txErrorCounter = 0;
            statistics_.rxErrorCounter = 0;
        }
        running_ = true;
        return {};
    }

    Result<void> stop() override
    {
        if (!running_)
        {
            return {};
        }

        // A generator left on outlives this process on the adapter, so it is
        // turned off before the controller goes to reset. Only when it was
        // turned on, so a plain stop sends what it always has.
        if (injecting_.exchange(false))
        {
            auto off = set_error_injection(ErrorInjection::off());
            if (!off.has_value())
            {
                SPDLOG_WARN("[pcan] {}: could not turn the error generator off: {}",
                            id_.toString(), to_string(off.error()));
            }
        }

        std::vector<uint8_t> commands;
        append_command(commands, localChannel_, Opcode::ResetMode);
        auto sent = device_->send_commands(std::move(commands));

        running_ = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            statistics_.state = BusState::Stopped;
        }
        arrived_.notify_all();

        return sent;
    }

    bool running() const override { return running_ && !lost_; }

    // --- traffic ------------------------------------------------------------

    Result<void> send(const helpers::CanFrame& frame) override
    {
        if (lost_)
        {
            return not_found(fmt::format("{} was unplugged", id_.toString()));
        }
        if (!running_)
        {
            return invalid_state(fmt::format("{} is not running", id_.toString()));
        }
        if (listenOnly_)
        {
            return invalid_state(
                fmt::format("{} is listen-only and cannot transmit", id_.toString()));
        }

        std::vector<uint8_t> buffer;
        auto encoded = append_tx_frame(buffer, localChannel_, frame, bitrate_.fd());
        if (!encoded.has_value())
        {
            return encoded;
        }
        finish_frame_buffer(buffer);

        auto sent = device_->send_frames(localChannel_, buffer);
        if (!sent.has_value())
        {
            std::lock_guard<std::mutex> lock(mutex_);
            statistics_.txDropped++;
            return sent;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        statistics_.txFrames++;
        statistics_.txBytes += frame.len;
        return {};
    }

    Result<size_t> receive(std::span<helpers::CanFrame> out, Duration timeout) override
    {
        if (out.empty())
        {
            return size_t { 0 };
        }

        std::unique_lock<std::mutex> lock(mutex_);
        if (queue_.empty())
        {
            arrived_.wait_for(lock, timeout,
                              [this] { return !queue_.empty() || !running_ || lost_; });
        }
        // What arrived before the unplug is still handed over; after that the
        // caller is told, so it can reopen rather than wait on a dead device.
        if (queue_.empty() && lost_)
        {
            return not_found(fmt::format("{} was unplugged", id_.toString()));
        }

        size_t count = 0;
        while (count < out.size() && !queue_.empty())
        {
            out[count++] = queue_.front();
            queue_.pop_front();
        }
        return count;
    }

    Statistics statistics() const override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return statistics_;
    }

    // --- fault injection ----------------------------------------------------

    Result<void> set_error_injection(const ErrorInjection& injection) override
    {
        if (lost_)
        {
            return not_found(fmt::format("{} was unplugged", id_.toString()));
        }
        // Turning it off is always allowed: it is the way out.
        if (injection.mode != ErrorInjection::Mode::Off)
        {
            if (!running_)
            {
                return invalid_state(fmt::format("{} is not running", id_.toString()));
            }
            // Six dominant bits is a transmission. Listen-only promises none.
            if (listenOnly_)
            {
                return invalid_state(fmt::format(
                    "{} is listen-only and cannot inject errors", id_.toString()));
            }
        }

        auto groups = build_error_injection_groups(localChannel_, injection);
        if (!groups.has_value())
        {
            return std::unexpected(groups.error());
        }
        // In order, one transfer each: the targeted form's part 1 must arrive
        // before part 2.
        for (auto& group : *groups)
        {
            auto sent = device_->send_commands(std::move(group));
            if (!sent.has_value())
            {
                return sent;
            }
        }

        injecting_ = injection.mode != ErrorInjection::Mode::Off;
        SPDLOG_WARN("[pcan] {}: error injection {} (bit {}, id 0x{:X}, destroy {}, pass {}, "
                    "repeat {})",
                    id_.toString(), to_string(injection.mode), injection.bitPosition,
                    injection.identifier, injection.destroyCount, injection.passCount,
                    injection.repeatCount);
        return {};
    }

    // --- from the device's reader thread ------------------------------------

    void on_device_lost() override
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lost_ = true;
            statistics_.state = BusState::Stopped;
        }
        arrived_.notify_all();
    }

    void on_record(const Record& record) override
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);

            switch (record.type)
            {
            case RecordType::CanRx:
                if (queue_.size() >= queueDepth_)
                {
                    queue_.pop_front();
                    statistics_.rxDropped++;
                }
                queue_.push_back(record.frame);
                statistics_.rxFrames++;
                statistics_.rxBytes += record.frame.len;
                break;

            case RecordType::Status:
                if (record.state == BusState::BusOff && statistics_.state != BusState::BusOff)
                {
                    statistics_.busOffCount++;
                }
                statistics_.state = record.state;
                break;

            case RecordType::Error:
                // Not decoded yet; docs/libs/can_pcan.md has what the type byte
                // was seen to mean on a Pro FD.
                SPDLOG_TRACE("[pcan] {}: error record type 0x{:02X} code 0x{:02X} tx {} rx {}",
                             id_.toString(), record.errorTypeByte, record.errorCodeByte,
                             record.txErrorCounter, record.rxErrorCounter);
                statistics_.rxErrorCounter = record.rxErrorCounter;
                statistics_.txErrorCounter = record.txErrorCounter;
                statistics_.errorFrames++;
                break;

            case RecordType::Overrun:
                // The adapter itself dropped frames. Counting these is what
                // separates a trace with holes in it from one without.
                statistics_.rxDropped++;
                break;

            case RecordType::Calibration:
                // Start-up asks for these to stop; one arriving means that
                // request was not understood.
                SPDLOG_TRACE("[pcan] {}: calibration record", id_.toString());
                break;

            case RecordType::CanTx:
            case RecordType::BusLoad:
            case RecordType::CacheCritical:
                break;
            }
        }

        if (record.type == RecordType::CanRx)
        {
            arrived_.notify_one();
        }
    }

private:
    Result<void> apply_bitrate(const Bitrate& bitrate)
    {
        auto nominal = solve_bit_timing(bitrate.nominalBps, bitrate.nominalSamplePointPermille,
                                        nominal_bit_timing_limits());
        if (!nominal.has_value())
        {
            return std::unexpected(nominal.error());
        }

        std::vector<uint8_t> commands;
        // Reset first: timing is only accepted while the controller is out of
        // normal mode.
        append_command(commands, localChannel_, Opcode::ResetMode);
        append_clock(commands, localChannel_, kClock80MHz);
        append_timing_slow(commands, localChannel_, *nominal);

        if (bitrate.fd())
        {
            auto data = solve_bit_timing(bitrate.dataBps, bitrate.dataSamplePointPermille,
                                         data_bit_timing_limits());
            if (!data.has_value())
            {
                return std::unexpected(data.error());
            }
            append_timing_fast(commands, localChannel_, *data);
            SPDLOG_INFO("[pcan] {}: nominal {}, data {}", id_.toString(), nominal->toString(),
                        data->toString());
        }
        else
        {
            SPDLOG_INFO("[pcan] {}: {}", id_.toString(), nominal->toString());
        }

        return device_->send_commands(std::move(commands));
    }

    ChannelId id_;
    std::string description_;
    std::shared_ptr<PcanDevice> device_;
    uint8_t localChannel_ { 0 };

    mutable std::mutex mutex_;
    std::condition_variable arrived_;
    std::deque<helpers::CanFrame> queue_;

    Bitrate bitrate_;
    std::atomic<bool> listenOnly_ { false };
    // Like the bit rate: written only from the configuring thread.
    ControllerOptions controllerOptions_ {};
    std::atomic<bool> running_ { false };
    // A NextFrame request has fired once and is spent, but nothing reports
    // that, so any non-Off request counts as on until turned off.
    std::atomic<bool> injecting_ { false };
    // Set by the device when the adapter is unplugged. Never cleared: a
    // replugged adapter is a new device, reached by opening the channel again.
    std::atomic<bool> lost_ { false };
    size_t queueDepth_ { 8192 };
    Statistics statistics_ {};
};

// ============================================================================
// Backend
// ============================================================================

// Where a channel lives on the hardware: which USB interface, and which of that
// interface's two channels.
//
// A PCAN-USB X6 is six CAN channels behind three USB interfaces of two, so
// channel 4 is interface 2's local channel 0. The one- and two-channel products
// are all interface 0. This mapping is the piece most in need of confirmation
// against a real X6 -- and PEAK's own driver suggests it is wrong: it binds
// the X6 as a whole device and reads a module slot (0..2) from the device-info
// record, which looks like three two-channel devices, not one with three
// interfaces. The X6 is not a supported target; this is noted, not fixed.
struct ChannelLocation
{
    uint8_t usbInterface { 0 };
    uint8_t localChannel { 0 };
};

ChannelLocation locate(uint8_t channel)
{
    return ChannelLocation { static_cast<uint8_t>(channel / kChannelsPerInterface),
                             static_cast<uint8_t>(channel % kChannelsPerInterface) };
}

// What enumerate() can say about a device without going as far as opening a
// channel on it. It mirrors the checks in PcanDevice::open() deliberately: the
// value of ChannelInfo::available is that it answers the same question open()
// will, and a probe that tested something else would just be a second opinion.
struct Availability
{
    bool available { true };
    std::string reason;
    std::string serial;
};

Availability probe(libusb_device* device, uint8_t usbInterface, const PcanOptions& options)
{
    Availability result;

    libusb_device_handle* handle = nullptr;
    const int rc = libusb_open(device, &handle);
    if (rc != LIBUSB_SUCCESS)
    {
        result.available = false;
        result.reason = libusb_strerror(static_cast<libusb_error>(rc));
        if (rc == LIBUSB_ERROR_ACCESS)
        {
            result.reason += " -- a udev rule for vendor 0x0c72 is missing";
        }
        return result;
    }

    // Free now that the device is open, and the only way a caller learns the
    // serial it needs to write 'pcan:<serial>' in a config file.
    libusb_device_descriptor descriptor {};
    if (libusb_get_device_descriptor(device, &descriptor) == LIBUSB_SUCCESS
        && descriptor.iSerialNumber != 0)
    {
        std::array<unsigned char, 64> text {};
        const int length = libusb_get_string_descriptor_ascii(
            handle, descriptor.iSerialNumber, text.data(), static_cast<int>(text.size()) - 1);
        if (length > 0)
        {
            result.serial.assign(reinterpret_cast<const char*>(text.data()),
                                 static_cast<size_t>(length));
        }
    }

#if defined(__linux__)
    if (libusb_kernel_driver_active(handle, usbInterface) == 1 && !options.detachKernelDriver)
    {
        result.available = false;
        result.reason = fmt::format(
            "the kernel's peak_usb driver holds interface {}; use the socketcan backend, or set "
            "pcan_detach_kernel_driver",
            usbInterface);
    }
#else
    (void)usbInterface;
    (void)options;
#endif

    libusb_close(handle);
    return result;
}

class PcanBackend : public Backend
{
public:
    explicit PcanBackend(const PcanOptions& options)
        : options_(options)
    {
        const int rc = libusb_init(&context_);
        if (rc != LIBUSB_SUCCESS)
        {
            SPDLOG_WARN("[pcan] libusb could not be initialised: {}",
                        libusb_strerror(static_cast<libusb_error>(rc)));
            context_ = nullptr;
        }
    }

    ~PcanBackend() override
    {
        // Devices hold a handle from this context, so they have to be gone
        // before it is.
        devices_.clear();
        if (context_ != nullptr)
        {
            libusb_exit(context_);
        }
    }

    const std::string& name() const override { return name_; }

    std::vector<ChannelInfo> enumerate() override
    {
        std::vector<ChannelInfo> found;
        if (context_ == nullptr)
        {
            return found;
        }

        libusb_device** list = nullptr;
        const ssize_t count = libusb_get_device_list(context_, &list);
        if (count < 0)
        {
            SPDLOG_WARN("[pcan] cannot enumerate USB devices: {}",
                        libusb_strerror(static_cast<libusb_error>(count)));
            return found;
        }

        // Devices are indexed in discovery order, so `pcan:0` is the first
        // adapter found. A serial number is the stable way to name one, but it
        // costs a device open to read, so it is not used for the index.
        int adapterIndex = 0;
        for (ssize_t i = 0; i < count; ++i)
        {
            libusb_device_descriptor descriptor {};
            if (libusb_get_device_descriptor(list[i], &descriptor) != LIBUSB_SUCCESS)
            {
                continue;
            }
            if (descriptor.idVendor != kPeakVendorId)
            {
                continue;
            }

            const uint8_t channels = channel_count_for_product(descriptor.idProduct);
            if (channels == 0)
            {
                // A PEAK device this backend does not drive -- the classic
                // PCAN-USB, most likely. Worth saying so rather than being
                // silent about hardware that is plainly there.
                ChannelInfo info;
                info.id = ChannelId { "pcan", std::to_string(adapterIndex), 0 };
                info.description = fmt::format("PEAK device 0x{:04X}", descriptor.idProduct);
                info.available = false;
                info.unavailableReason =
                    "this backend drives the PCAN-USB FD family (0x0011, 0x0012, 0x0014) only";
                found.push_back(std::move(info));
                ++adapterIndex;
                continue;
            }

            for (uint8_t channel = 0; channel < channels; ++channel)
            {
                ChannelInfo info;
                info.id = ChannelId { "pcan", std::to_string(adapterIndex), channel };
                info.description = fmt::format("{} channel {}", product_name(descriptor.idProduct),
                                               channel);
                info.supportsFd = true;

                // Costs an open and close per channel, on a path that runs
                // when a human asks what is attached. Worth it: without this
                // --list called an adapter held by the kernel driver
                // available, and the only way to find out otherwise was to
                // configure a bridge against it and watch it fail.
                auto probed = probe(list[i], locate(channel).usbInterface, options_);
                info.available = probed.available;
                info.unavailableReason = std::move(probed.reason);
                info.serial = std::move(probed.serial);

                found.push_back(std::move(info));
            }
            ++adapterIndex;
        }

        libusb_free_device_list(list, 1);
        return found;
    }

    Result<std::shared_ptr<Channel>> open(const ChannelId& id, const OpenOptions& options) override
    {
        if (context_ == nullptr)
        {
            return unsupported("libusb is not available in this build");
        }

        unsigned int adapterIndex = 0;
        const char* begin = id.device.data();
        const char* end = begin + id.device.size();
        auto [ptr, ec] = std::from_chars(begin, end, adapterIndex);
        const bool byIndex = ec == std::errc {} && ptr == end;

        libusb_device** list = nullptr;
        const ssize_t count = libusb_get_device_list(context_, &list);
        if (count < 0)
        {
            return io_error("cannot enumerate USB devices", static_cast<int>(count));
        }

        libusb_device* match = nullptr;
        uint16_t productId = 0;
        int seen = 0;
        for (ssize_t i = 0; i < count && match == nullptr; ++i)
        {
            libusb_device_descriptor descriptor {};
            if (libusb_get_device_descriptor(list[i], &descriptor) != LIBUSB_SUCCESS)
            {
                continue;
            }
            if (descriptor.idVendor != kPeakVendorId
                || channel_count_for_product(descriptor.idProduct) == 0)
            {
                continue;
            }

            if (byIndex)
            {
                if (static_cast<unsigned int>(seen) == adapterIndex)
                {
                    match = list[i];
                    productId = descriptor.idProduct;
                }
                ++seen;
            }
            else
            {
                // Naming a device by serial means reading a string descriptor,
                // which needs the device open. Do it only when asked.
                libusb_device_handle* probe = nullptr;
                if (libusb_open(list[i], &probe) != LIBUSB_SUCCESS)
                {
                    continue;
                }
                unsigned char serial[64] = { 0 };
                const int length = libusb_get_string_descriptor_ascii(
                    probe, descriptor.iSerialNumber, serial, sizeof(serial) - 1);
                libusb_close(probe);
                if (length > 0
                    && id.device == reinterpret_cast<const char*>(serial))
                {
                    match = list[i];
                    productId = descriptor.idProduct;
                }
            }
        }

        if (match == nullptr)
        {
            libusb_free_device_list(list, 1);
            return not_found(fmt::format(
                "no PCAN-USB FD adapter matching '{}'. Run with --list to see what is attached",
                id.device));
        }

        const uint8_t channels = channel_count_for_product(productId);
        if (id.channel >= channels)
        {
            libusb_free_device_list(list, 1);
            return not_found(fmt::format("{} has {} channel(s); there is no channel {}",
                                         product_name(productId), channels, id.channel));
        }

        const ChannelLocation location = locate(id.channel);

        // One PcanDevice per (adapter, USB interface), shared by the channels
        // on it. This is what lets both channels of a Pro FD be open at once:
        // the second open finds the first's handle rather than failing.
        const DeviceKey key { id.device, location.usbInterface };
        std::shared_ptr<PcanDevice> device;
        {
            std::lock_guard<std::mutex> lock(devicesMutex_);
            auto it = devices_.find(key);
            if (it != devices_.end())
            {
                device = it->second.lock();
            }
            if (device == nullptr)
            {
                auto opened
                    = PcanDevice::open(context_, match, productId, location.usbInterface, options_);
                if (!opened.has_value())
                {
                    libusb_free_device_list(list, 1);
                    return std::unexpected(opened.error());
                }
                device = *opened;
                devices_[key] = device;
            }
        }
        libusb_free_device_list(list, 1);

        auto channel
            = std::make_shared<PcanChannel>(id, std::move(device), location.localChannel, options);

        auto applied = channel->set_bitrate(options.bitrate);
        if (!applied.has_value())
        {
            return std::unexpected(applied.error());
        }
        if (options.start)
        {
            auto started = channel->start();
            if (!started.has_value())
            {
                return std::unexpected(started.error());
            }
        }

        return channel;
    }

private:
    using DeviceKey = std::pair<std::string, uint8_t>;

    std::string name_ { "pcan" };
    PcanOptions options_;
    libusb_context* context_ { nullptr };

    std::mutex devicesMutex_;
    // Weak, so a device closes when its last channel goes rather than living
    // as long as the backend does.
    std::map<DeviceKey, std::weak_ptr<PcanDevice>> devices_;
};

} // namespace

std::shared_ptr<Backend> make_pcan_backend(const PcanOptions& options)
{
    return std::make_shared<PcanBackend>(options);
}

} // namespace can::pcan

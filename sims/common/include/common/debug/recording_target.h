// A CoreTarget whose machine can tell a recorder what its program does (common/recorder.h): the profile that `sim study`
// takes. The machine has record(Recorder*) and recorder().
#pragma once

#include <fstream>
#include <memory>
#include <string>
#include <utility>

#include "common/debug/core_target.h"
#include "common/profile.h"

namespace sim::common {

template <DebuggedMachine Machine, const CoreInfo& kCore, class Recorder>
class RecordingTarget : public CoreTarget<Machine, kCore> {
   public:
    ~RecordingTarget() override {
        this->m_.record(nullptr);
    }
    RecordingTarget(const RecordingTarget&) = delete;
    RecordingTarget& operator=(const RecordingTarget&) = delete;

    std::string firmware() const final {
        return firmware_;
    }

    bool set_profiling(bool on) final {
        if (on && !recorder_) {
            recorder_ = make_recorder();
        }
        this->m_.record(on ? recorder_.get() : nullptr);
        return true;
    }
    void clear_profile() final {
        if (recorder_) {
            recorder_->clear();
        }
    }
    nlohmann::json profile_status() const final {
        const Recorder* const r = recorder_.get();
        return {{"recording", this->m_.recorder() != nullptr},
                {"instructions", r != nullptr ? r->instructions() : 0},
                {"branches", r != nullptr ? r->branches() : 0},
                {"accesses", r != nullptr ? r->accesses() : 0}};
    }
    bool write_profile(const std::string& path, std::string& error) const final {
        if (!recorder_) {
            error = "nothing was recorded";
            return false;
        }
        Profile profile = recorder_->profile();
        profile.board = board_;
        profile.firmware = firmware_;
        std::ofstream out(path, std::ios::binary);
        out << to_text(profile);
        out.close();
        if (!out) {
            error = "cannot write " + path;
            return false;
        }
        return true;
    }

   protected:
    // Which firmware a profile is of: the board as `sim` names it, and the hash that its study goes by.
    struct Identity {
        std::string board{};
        std::string firmware{};
    };
    RecordingTarget(Machine& machine, std::span<const Register<Machine>> registers, Symbols symbols, Identity identity)
        : CoreTarget<Machine, kCore>(machine, registers, std::move(symbols)),
          board_(std::move(identity.board)),
          firmware_(std::move(identity.firmware)) {
    }

    virtual std::unique_ptr<Recorder> make_recorder() const = 0;

   private:
    const std::string board_;
    const std::string firmware_;
    std::unique_ptr<Recorder> recorder_;  // once asked for
};

}  // namespace sim::common

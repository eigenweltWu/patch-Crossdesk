#ifndef CROSSDESK_GUI_FILE_TRANSFER_WAVE_DISMISSAL_H_
#define CROSSDESK_GUI_FILE_TRANSFER_WAVE_DISMISSAL_H_

#include <chrono>
#include <cstdint>

namespace crossdesk::transfer_notification {

// Coordinates one-click dismissal across an entire active/queued burst of file
// transfers so closing the prompt once does not re-pop on the next queued file,
// while still allowing future independent transfers to show notifications.
class WaveDismissal {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  static constexpr auto kBurstGrace = std::chrono::seconds(2);

  void DismissWave(TimePoint now) {
    wave_suppressed_ = true;
    grace_until_ = now + kBurstGrace;
  }

  void Reset() {
    wave_suppressed_ = false;
    was_active_ = false;
    grace_until_ = {};
  }

  // Call once per sync tick with whether any transfer or batch task is still
  // active/queued. Returns true when notifications in this wave should be
  // auto-dismissed.
  bool UpdateAndShouldSuppress(bool has_unfinished_transfers,
                               TimePoint now,
                               bool permanently_muted) {
    if (permanently_muted) return true;
    if (!wave_suppressed_) {
      was_active_ = has_unfinished_transfers;
      return false;
    }
    if (has_unfinished_transfers) {
      was_active_ = true;
      grace_until_ = now + kBurstGrace;
      return true;
    }
    if (was_active_) {
      was_active_ = false;
      grace_until_ = now + kBurstGrace;
      return true;
    }
    if (now < grace_until_) {
      return true;
    }
    wave_suppressed_ = false;
    return false;
  }

  bool wave_suppressed() const { return wave_suppressed_; }

 private:
  bool wave_suppressed_ = false;
  bool was_active_ = false;
  TimePoint grace_until_{};
};

}  // namespace crossdesk::transfer_notification

#endif  // CROSSDESK_GUI_FILE_TRANSFER_WAVE_DISMISSAL_H_

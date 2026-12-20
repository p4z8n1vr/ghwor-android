/**
 * @file        ui/invite_prompt.h
 * @brief       Online play: the card for an invite received from a friend's title
 *              (IUISystem::ShowInvitePrompt)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, changes 92 and 96).
 */

#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

#include <rex/hid/input_system.h>
#include <rex/hid/pad.h>
#include <rex/types.h>
#include <rex/utility.h>

namespace rex::ui {

class IUISystem;

/**
 * A friend's title invites this one to its party (online play): a card at the top of the screen,
 * as an achievement's, says "<name> invites you to play" in the overlays' language
 * (IUISystem::GetOverlayLanguage) for kShowSeconds, with a bar for the time left. Holding START on
 * any controller, or Enter, for kHoldSeconds joins: the START pill fills as it is held, then
 * "Joining..." for a moment. Let it go by and the invite is ignored.
 *
 * Nothing is blocked: the title plays on under the card, except START, which the card takes while
 * it shows, so that holding it does not also pause the title. START comes through the input
 * system's host filter, from the title's reads (Filter, which the UI system combines with the quit
 * prompt's); a read while another dialog has the pads does not count.
 *
 * It shows when the title allows (SetCondition: Guitar Hero, not while a song is played): until
 * then it waits unseen, and the condition is asked on the UI thread every frame. A newer invite
 * replaces one not answered yet, which is answered as ignored, and the card starts again for it.
 */
class InvitePrompt {
 public:
  static constexpr f32 kShowSeconds = 15.0f;
  static constexpr f32 kHoldSeconds = 2.0f;

  explicit InvitePrompt(IUISystem& ui);

  /** Answers an invite still waiting as ignored. */
  ~InvitePrompt();

  InvitePrompt(const InvitePrompt&) = delete;
  InvitePrompt& operator=(const InvitePrompt&) = delete;

  /** Starts showing invites. UI thread, when the window opens. */
  void Attach();

  /** Stops showing invites: one waiting is answered as ignored. UI thread, when it closes. */
  void Detach();

  /**
   * Shows an invite. Without a window it is ignored at once. Any thread.
   *
   * @param inviter The friend's name.
   * @param answer Called once with the player's choice, true to join; on the UI thread, or on
   *        the calling thread when the invite is ignored at once.
   */
  void Show(std::string inviter, MoveOnlyFunction<void(bool accept)> answer);

  /**
   * Sets when the title may show the card. Empty: at once. Any thread.
   *
   * @param condition Asked on the UI thread every frame while an invite waits; it must not call
   *        back into the prompt.
   */
  void SetCondition(MoveOnlyFunction<bool()> condition);

  /** Reports whether the card shows an invite still to be answered. Any thread. */
  bool IsOpen() const;

  /**
   * The host input filter's part (IInputSystem::HostInputFilter): while the card shows, it takes
   * the reads in which START is held and records since when. On the title's reading thread with
   * the input lock held.
   *
   * @return True to take the read.
   */
  bool Filter(u32 user, const rex::hid::PadState& state, bool blocked);

 private:
  class Card;
  friend class Card;
  using Clock = std::chrono::steady_clock;

  /** Adds the card for the invite waiting, unless it is added. UI thread. */
  void OpenCard();

  /**
   * Takes the waiting invite's answer and calls it.
   *
   * @return False when no invite waits.
   */
  bool Answer(bool accept);

  /**
   * Answers the invite the card shows, unless a newer one replaced it.
   *
   * @param generation The invite's generation_.
   * @return False when it was replaced or answered already.
   */
  bool AnswerIf(u64 generation, bool accept);

  /** Takes the waiting invite's answer, and the card's state with it. Under mutex_. */
  MoveOnlyFunction<void(bool)> TakeAnswerLocked();

  IUISystem& ui_;

  // UI thread.
  bool attached_ = false;
  bool card_added_ = false;

  mutable std::mutex mutex_;
  std::string inviter_;
  MoveOnlyFunction<void(bool)> answer_;
  /** Counts the invites shown, so that the card starts again for a newer one. */
  u64 generation_ = 0;
  std::shared_ptr<MoveOnlyFunction<bool()>> condition_;
  /** The card shows an invite still to be answered: START is taken. */
  bool open_ = false;
  /** Since when each user holds START while the card shows; the epoch when not. */
  std::array<Clock::time_point, rex::hid::IInputSystem::kMaxUsers> held_since_{};
};

}  // namespace rex::ui

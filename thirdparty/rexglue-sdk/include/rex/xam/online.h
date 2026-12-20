/**
 * @file        xam/online.h
 * @brief       Online play between friends (kernel.online_play), as the host app sees it
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 95).
 */

#pragma once

#include <memory>
#include <vector>

#include <rex/module.h>
#include <rex/types.h>
#include <rex/utility.h>

namespace rex::xam {

/**
 * What the host app tells online play about its title. The XAM module serves it; the app finds it
 * with REX_INTERFACE(rex::xam::IXAMOnline). What it sets holds for every title the module runs,
 * the one running now and those launched later.
 */
REX_DECLARE_INTERFACE(IXAMOnline, 2)
  virtual ~IXAMOnline() = default;

  /**
   * Sets when the title may be told of an accepted invite (XN_LIVE_INVITE_ACCEPTED): once the
   * gate has been open for a second. A title acts on the notification at once, and one told while
   * it loads may join the party in the middle of building its menus (Guitar Hero: Metallica
   * leaving a song crashed so). The invite itself is still shown and answered at once. Any
   * thread.
   *
   * @param gate The test, true when the title may be told. It reads the title's state, may be
   *        asked on several threads at once, and must not call back into XAM. An empty function
   *        tells the title at once, the default.
   */
  virtual void SetInviteGate(MoveOnlyFunction<bool()> gate) = 0;

  /**
   * Sets a block of data of the app's own (up to 16 MiB) that every peer of the title receives
   * whole, whenever it connects and again when the block changes: what the app's copy of the game
   * has that another may lack (Guitar Hero: Warriors of Rock's charts of the player's own songs).
   * Only its contents' hash tells one block from another. An empty one takes it back. Any thread.
   */
  virtual void SetTitleData(std::vector<u8> data) = 0;

  /** Another player's title. */
  struct TitlePeer {
    u64 xuid = 0;
    bool connected = false;
    /** A member of a session the title is in: someone it plays with, not only a friend around. */
    bool in_session = false;
    /** The peer's block, null while it has not come or with a build that has none. */
    std::shared_ptr<const std::vector<u8>> data;
  };

  /** Returns the peers connected and the members of the title's sessions. Any thread. */
  [[nodiscard]] virtual std::vector<TitlePeer> GetTitlePeers() = 0;
};

}  // namespace rex::xam

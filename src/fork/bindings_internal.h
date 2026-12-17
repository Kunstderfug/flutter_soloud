// The narrow part of src/bindings.cpp's engine state that the fork's entry
// points (src/fork/fork_bindings.cpp) may use. Defined at the end of
// bindings.cpp, which owns `player`, `init_deinit_mutex` and
// the Player pin counters; nothing here hands out the engine for keeps.
//
// Helpers follow bindings.cpp's admission and lifetime rules. Lock ordering
// is bindings.cpp's:
// `init_deinit_mutex -> loadMutex -> sounds_mutex -> audio mutex`. The pin
// counter mutex is a leaf; teardown drains pins before destroying the Player.
#pragma once

#ifndef FORK_BINDINGS_INTERNAL_H
#define FORK_BINDINGS_INTERNAL_H

#include "../enums.h"

#include <mutex>

class Player;

namespace soloud_fork
{
  /// The engine's current Player, read afresh at every use, like the
  /// `player.get()` checks of the unguarded exports in bindings.cpp. It pins
  /// nothing: an export using it keeps the admission rules it had there.
  class EnginePlayer
  {
  public:
    /// True when a Player exists (initialized or not).
    explicit operator bool() const;
    Player *operator->() const;
  };

  /// A nonblocking try-lock on init_deinit_mutex, held for the scope. While it
  /// is held, no init or dispose can start.
  class InitDeinitTryLock
  {
  public:
    InitDeinitTryLock();
    bool ownsLock() const;

  private:
    std::unique_lock<std::mutex> mLock;
  };

  /// Runs the plugin audio barrier under a counted operation PlayerPin. It
  /// waits for teardown instead of giving up, then pins the installed Player
  /// (possibly null). The callback must not wait for teardown or shut plugins
  /// down: both can need this pin to be released.
  void withPlayerLifetimePin(void (*barrier)(Player *));

  /// Runs [operation] on the initialized Player under a counted operation
  /// PlayerPin, as the upstream exports do, so a teardown waits for it. Returns
  /// backendNotInited without calling it when there is no such Player or a
  /// teardown has begun. No C++ exception leaves it.
  PlayerErrors withPlayerOperation(PlayerErrors (*operation)(Player &, void *),
                                   void *context) noexcept;

  /// Called by dispose while it excludes Player pins, after
  /// Player::dispose() and before the Player is destroyed.
  void onDisposeUnderLifetimeLock();

  /// Called by dispose after it accepts Player pins again and has shut the
  /// VST3 host down.
  void onDisposePluginShutdown();
} // namespace soloud_fork

#endif // FORK_BINDINGS_INTERNAL_H

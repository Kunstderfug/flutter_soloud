import 'package:flutter_soloud/src/filters/custom_filter.dart';
import 'package:meta/meta.dart';

/// A loaded plugin effect that is not tied to one filter slot: it keeps its
/// settings and its open editor while the buses it runs on come and go.
///
/// Use one instance in one place at a time. It has a single sound memory, so
/// two filter chains, or a filter chain and an offline render, must not run
/// it at once.
@experimental
mixin DetachedEffect {
  /// The plugin's filter callback as a native address, for code that
  /// runs the plugin itself, such as an offline render on another isolate.
  ///
  /// Keep the plugin loaded until the last call returned: unloading waits for
  /// the engine's audio thread, not for other callers.
  int get callbackAddress;

  /// What to pass to [callbackAddress] as its user data.
  int get userDataAddress;

  /// Runs the plugin in [slot], a global or bus slot, activating the slot
  /// when it is not active.
  ///
  /// The slot stays the caller's: deactivate it, or dispose its bus, before
  /// attaching the plugin somewhere else. Disposing the plugin leaves an
  /// attached slot passing its sound through unchanged.
  ///
  /// Throws [ArgumentError] for the slot of a single sound, and
  /// [StateError] when the plugin was disposed.
  void attachTo(CustomFilterSlot slot) {
    if (slot.soundHash != null) {
      throw ArgumentError.value(
        slot,
        'slot',
        'A plugin effect needs a global or bus filter slot, not the slot of '
            'a single sound.',
      );
    }
    // Read before the slot is touched: a disposed plugin throws here.
    final callback = callbackAddress;
    final userData = userDataAddress;
    final activatedHere = slot.index < 0;
    if (activatedHere) {
      slot.activate();
    }
    try {
      slot.setNativeCallback(
        callbackAddress: callback,
        userdataAddress: userData,
      );
    } catch (_) {
      if (activatedHere) {
        try {
          slot.deactivate();
        } catch (_) {}
      }
      rethrow;
    }
  }

  /// Clears the plugin's sound memory (delay lines, reverb tails) and sets
  /// it up for [offline] or real-time rendering. Its settings stay. A plugin
  /// that refuses the mode keeps the one it had and still processes.
  ///
  /// Throws [StateError] when the plugin was disposed.
  void reset({bool offline = false});
}

// Fork additions to the VST3 host: an effect that isn't tied to one slot.
part of '../vst3/vst3_host_ffi.dart';

/// Loads VST3 effects without a filter slot.
@experimental
extension Vst3HostDetached on Vst3Host {
  /// Loads a VST3 audio effect without attaching it to anything. Run it with
  /// [DetachedEffect.attachTo].
  ///
  /// [sampleRate] must be the rate of the audio it will filter.
  @experimental
  Vst3DetachedEffect loadDetachedEffect({
    required String bundlePath,
    required int sampleRate,
    String? classUid,
    int maxBlockSize = 2048,
    Channels channels = Channels.stereo,
  }) {
    if (!isSupported) {
      throw SoLoudCppException.fromPlayerError(PlayerErrors.invalidParameter);
    }
    _ensureGuiEditCallbackRegistered();
    return Vst3DetachedEffect._(
      _loadNativePlugin(
        bundlePath: bundlePath,
        classUid: classUid,
        sampleRate: sampleRate,
        maxBlockSize: maxBlockSize,
        channels: channels.count,
      ),
    );
  }
}

/// A loaded VST3 audio effect that isn't tied to one filter slot.
@experimental
class Vst3DetachedEffect extends Vst3PluginBase with DetachedEffect {
  Vst3DetachedEffect._(super.pluginHandle) : super._();

  @override
  int get callbackAddress {
    _checkNotDisposed();
    return ffigen.soloud_vst3GetFilterCallbackPtr().address;
  }

  @override
  int get userDataAddress {
    _checkNotDisposed();
    return ffigen.soloud_vst3GetPluginUserData(pluginHandle).address;
  }

  @override
  void reset({bool offline = false}) {
    _checkNotDisposed();
    final error = ffigen.soloud_vst3Reset(pluginHandle, offline ? 1 : 0);
    final err = PlayerErrors.values[error.value];
    if (err != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(err);
    }
  }

  void _checkNotDisposed() {
    if (_disposed) {
      throw StateError('The VST3 plugin $pluginHandle was disposed.');
    }
  }
}

// Fork additions to the VST3 host's web stub.
part of '../vst3/vst3_host_web.dart';

/// Web stub: there are no plugins on the Web platform.
@experimental
extension Vst3HostDetached on Vst3Host {
  /// Always throws on the Web platform.
  @experimental
  Vst3DetachedEffect loadDetachedEffect({
    required String bundlePath,
    required int sampleRate,
    String? classUid,
    int maxBlockSize = 2048,
    Channels channels = Channels.stereo,
  }) => throw SoLoudCppException.fromPlayerError(PlayerErrors.invalidParameter);
}

/// Web stub for a loaded VST3 effect without a slot. It cannot be created on
/// the Web platform.
@experimental
abstract class Vst3DetachedEffect extends Vst3PluginBase with DetachedEffect {}

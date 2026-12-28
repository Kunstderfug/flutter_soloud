// fork: the envelope of `SoLoud.setVoiceEnvelope`. Re-exported through
// fork_enums.dart, so the package's public API sees it without an upstream
// import change. See FORK_MAINTENANCE.md.

import 'package:meta/meta.dart';

/// The shape of a fade in a [VoiceEnvelope].
///
/// WARNING: Keep these in sync with `VoiceFadeCurve` in
/// `src/soloud/include/soloud_fork_voice_envelope.h`.
enum VoiceFadeCurve {
  /// No fade: the gain is 1 everywhere, whatever the length.
  none(0),

  /// A straight line: `t` for a fade in and `1 - t` for a fade out, where `t`
  /// goes from 0 to 1 over the fade.
  linear(1),

  /// `sin(t * pi / 2)` for a fade in and `cos(t * pi / 2)` for a fade out. A
  /// crossfade of two unrelated sounds keeps its power.
  equalPower(2);

  const VoiceFadeCurve(this.value);

  /// The integer value representing the enum in native code.
  final int value;
}

/// A clip gain, a fade in, a fade out and two ramps at the edges of a loop,
/// for one voice. See `SoLoud.setVoiceEnvelope`.
///
/// Every start and length is a whole number of frames at the engine's output
/// rate. Frame 0 is the first one the voice produces after its start. The gain
/// of frame `n` is the product of all parts:
///
/// - fade in: `t = (n - fadeInStartFrame) / fadeInLengthFrames`, from 0 to 1;
///   silent before it, 1 after it.
/// - fade out: the same with the fade-out values, from 1 to 0; 1 before it,
///   silent after it.
/// - boundary in: a linear fade in from frame 0.
/// - boundary out: a linear fade out from [boundaryOutStartFrame].
///
/// To start in the middle of a fade, move its start back by what is skipped:
/// a voice that starts 1000 frames into its clip has a [fadeInStartFrame] of
/// -1000. The curve then goes on where it would have been. The boundary ramps
/// are separate, so a loop that starts or ends inside a fade can have both.
@immutable
final class VoiceEnvelope {
  /// An envelope. With no arguments it leaves the voice as it is.
  const VoiceEnvelope({
    this.clipGain = 1,
    this.fadeInStartFrame = 0,
    this.fadeInLengthFrames = 0,
    this.fadeInCurve = VoiceFadeCurve.linear,
    this.fadeOutStartFrame = 0,
    this.fadeOutLengthFrames = 0,
    this.fadeOutCurve = VoiceFadeCurve.linear,
    this.boundaryInLengthFrames = 0,
    this.boundaryOutStartFrame = -1,
    this.boundaryOutLengthFrames = 0,
  });

  /// The gain of the whole clip: finite and not negative. With 0 the voice
  /// plays on silently.
  final double clipGain;

  /// Where the fade in starts. Negative when the voice starts inside it.
  final int fadeInStartFrame;

  /// The length of the fade in, or 0 for none.
  final int fadeInLengthFrames;

  /// The shape of the fade in.
  final VoiceFadeCurve fadeInCurve;

  /// Where the fade out starts. Negative when the voice starts inside it.
  final int fadeOutStartFrame;

  /// The length of the fade out, or 0 for none.
  final int fadeOutLengthFrames;

  /// The shape of the fade out.
  final VoiceFadeCurve fadeOutCurve;

  /// The length of the ramp up from frame 0, or 0 for none.
  final int boundaryInLengthFrames;

  /// Where the ramp down starts. A negative value turns it off.
  final int boundaryOutStartFrame;

  /// The length of the ramp down, or 0 for none.
  final int boundaryOutLengthFrames;
}

// fork: the result types of `SoLoud.getPlaybackAnchors`, exact
// played-position reading. Re-exported through fork_enums.dart, so the
// package's public API sees them without an upstream import change.
// See FORK_MAINTENANCE.md.

/// Whether a [PlaybackAnchor] can be used.
///
/// WARNING: Keep these in sync with `PlaybackAnchorState` in `src/enums.h`
/// and SoLoud's `PlaybackAnchorState` in `soloud.h`.
enum PlaybackAnchorState {
  /// The anchor is exact.
  ok(0),

  /// The anchor is exact and includes a pending start delay.
  delayed(1),

  /// The voice itself is paused. Every value is valid except
  /// [PlaybackAnchor.timeSeconds], which is NaN. Use it only to set up an
  /// incoming voice; it says nothing about whether the voice will be mixed
  /// once it is resumed.
  paused(2),

  /// The voice will not be mixed in the next pass: inaudible, a paused bus
  /// above it, an ended source, or a zero step.
  notPlaying(3),

  /// Not a live voice handle (voice-group handles included), or a broken bus
  /// chain.
  notFound(4),

  /// The render-ahead ring is on, so a mix is not heard when it is computed.
  renderAhead(5),

  /// The engine cannot say exactly which source frame is heard, for example
  /// a source without a read cursor, a running fader, an own filter on the
  /// voice, more playing voices than the active-voice limit, a bus that does
  /// not step one frame per output, or the silence of a loop gap
  /// (`SoLoud.setLoopGap`).
  inexact(6),

  /// This platform does not report anchors (web).
  unsupported(7);

  const PlaybackAnchorState(this.value);

  /// The integer returned by the native API.
  final int value;

  /// Maps a native integer state to its public Dart value.
  static PlaybackAnchorState fromValue(int value) => switch (value) {
    0 => ok,
    1 => delayed,
    2 => paused,
    3 => notPlaying,
    4 => notFound,
    5 => renderAhead,
    6 => inexact,
    7 => unsupported,
    _ => throw ArgumentError('Unknown value for PlaybackAnchorState: $value'),
  };

  /// True for [ok] and [delayed]: the anchor says exactly when its frame is
  /// heard.
  bool get isExact => this == ok || this == delayed;
}

/// Where one voice's next unread source frame is heard on the engine
/// timeline.
///
/// Project it forward only, to engine times at or after [timeSeconds]:
/// the source frame heard at engine time `t` is
/// `frame + (t - timeSeconds) * frameRate`, wrapped into the loop region
/// when the voice loops. With a loop gap (`SoLoud.setLoopGap`) that holds
/// only up to the loop end, where the silence starts. Up to one mix block
/// before [frame] is already read, so an anchor cannot say what is heard
/// before [timeSeconds].
///
/// Only [state] is meaningful unless the state is [PlaybackAnchorState.ok],
/// [PlaybackAnchorState.delayed] or [PlaybackAnchorState.paused]; the other
/// values are then NaN, 0 or null.
final class PlaybackAnchor {
  /// Create a playback anchor.
  const PlaybackAnchor({
    required this.state,
    required this.frame,
    required this.timeSeconds,
    required this.frameRate,
    required this.lagFrames,
    required this.baseRate,
    required this.passTimeSeconds,
    required this.busHandle,
    this.loopStartFrame,
    this.loopEndFrame,
  });

  /// An anchor with only a [state], every value unknown.
  const PlaybackAnchor.unknown(this.state)
    : frame = double.nan,
      timeSeconds = double.nan,
      frameRate = double.nan,
      lagFrames = double.nan,
      baseRate = double.nan,
      passTimeSeconds = double.nan,
      busHandle = 0,
      loopStartFrame = null,
      loopEndFrame = null;

  /// Builds an anchor from one voice's native [state] and its [valueCount]
  /// values starting at [offset] in [values].
  factory PlaybackAnchor.fromNative(
    int state,
    List<double> values,
    int offset,
  ) {
    final anchorState = PlaybackAnchorState.fromValue(state);
    int? frameOrNull(double value) =>
        value.isFinite && value >= 0 ? value.toInt() : null;
    final bus = values[offset + 8];
    return PlaybackAnchor(
      state: anchorState,
      frame: values[offset],
      timeSeconds: values[offset + 1],
      frameRate: values[offset + 2],
      lagFrames: values[offset + 3],
      baseRate: values[offset + 4],
      loopStartFrame: frameOrNull(values[offset + 5]),
      loopEndFrame: frameOrNull(values[offset + 6]),
      passTimeSeconds: values[offset + 7],
      busHandle: bus.isFinite && bus >= 0 ? bus.toInt() : 0,
    );
  }

  /// Values per voice in the native output buffer.
  static const int valueCount = 9;

  /// Whether the values can be used.
  final PlaybackAnchorState state;

  /// The next unread source frame. It has a fraction only when the mixer's
  /// read position is already past it.
  final double frame;

  /// Engine seconds at which [frame] is heard. NaN when the voice is paused.
  /// For a voice on a bus it can be earlier than the engine time returned
  /// with it, because the bus has already mixed that block; that does not
  /// mean the frame was already heard.
  final double timeSeconds;

  /// Source frames per engine second.
  final double frameRate;

  /// The resampler's lag in source frames: 0 for point, 1 for linear, 2 for
  /// Catmull-Rom.
  final double lagFrames;

  /// The voice's base sample rate.
  final double baseRate;

  /// Engine seconds of the next output of the pass that mixes this voice:
  /// the engine time for a voice on the main output, or its bus's own time.
  final double passTimeSeconds;

  /// The handle of the bus this voice plays on, or 0 for the main output.
  final int busHandle;

  /// The loop start frame, or null when the voice does not loop.
  final int? loopStartFrame;

  /// The effective loop end frame: the earlier of the loop end and the
  /// source length. Null when the voice does not loop.
  final int? loopEndFrame;

  @override
  String toString() =>
      'PlaybackAnchor(${state.name}, frame: $frame, time: $timeSeconds, '
      'rate: $frameRate, lag: $lagFrames, base: $baseRate, '
      'pass: $passTimeSeconds, bus: $busHandle, '
      'loop: $loopStartFrame..$loopEndFrame)';
}

/// The anchors of several voices, read under one engine lock hold.
final class PlaybackAnchors {
  /// Create a set of playback anchors.
  const PlaybackAnchors({
    required this.engineTimeSeconds,
    required this.anchors,
  });

  /// The engine time when the anchors were read.
  final double engineTimeSeconds;

  /// One anchor per requested handle, in the same order.
  final List<PlaybackAnchor> anchors;
}

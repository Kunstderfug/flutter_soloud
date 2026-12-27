/// Studio file codecs: WAV to FLAC or Ogg Opus, and an exact Ogg Opus
/// decoder. They need neither the playback engine nor an audio device.
library;

export 'studio_codec_types.dart';
export 'studio_codecs_web.dart' if (dart.library.ffi) 'studio_codecs_ffi.dart';

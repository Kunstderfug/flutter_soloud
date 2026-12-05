/// File-only FLAC peak reading. These jobs do not use the playback engine.
library;

export 'flac_peaks_web.dart' if (dart.library.ffi) 'flac_peaks_ffi.dart';
export 'peak_types.dart';

/// Flutter low level audio plugin using SoLoud library and FFI
library;

export 'src/audio_source.dart';
export 'src/audio_visualization_data.dart';
export 'src/capture/soloud_capture.dart'; // fork:
export 'src/clap/clap_host.dart'; // fork:
export 'src/enums.dart' hide PlayerErrors, PlayerStateNotification;
export 'src/exceptions/exceptions.dart';
export 'src/filters/amplitude_modulator_filter.dart';
export 'src/filters/bassboost_filter.dart';
export 'src/filters/biquad_resonant_filter.dart';
export 'src/filters/classical_leveler_filter.dart'; // fork:
export 'src/filters/compressor.dart';
export 'src/filters/custom_filter.dart';
export 'src/filters/echo_filter.dart';
export 'src/filters/filters.dart' hide deactivateFilter;
export 'src/filters/flanger_filter.dart';
export 'src/filters/freeverb_filter.dart';
export 'src/filters/limiter.dart';
export 'src/filters/lofi_filter.dart';
export 'src/filters/parametric_eq.dart';
export 'src/filters/pitchshift_filter.dart';
export 'src/filters/robotize_filter.dart';
export 'src/filters/wave_shaper_filter.dart';
export 'src/fork/detached_effect.dart'; // fork:
export 'src/fork/flac_peaks.dart'; // fork:
export 'src/fork/loaded_source_loudness.dart' // fork:
    show
        LoadedSourceLoudness,
        LoadedSourceLoudnessOutcome,
        LoadedSourceLoudnessValidity;
export 'src/fork/studio_codecs.dart'; // fork:
export 'src/helpers/capture_device.dart'; // fork:
export 'src/helpers/playback_device.dart';
export 'src/metadata.dart';
export 'src/mixing_bus.dart';
export 'src/realtime_stream.dart' hide refillRealtimeStreamBuffer;
export 'src/soloud.dart';
export 'src/soloud_isolate.dart';
export 'src/sound_handle.dart';
export 'src/sound_hash.dart';
export 'src/tools/soloud_tools.dart';
export 'src/vst3/vst3_host.dart';

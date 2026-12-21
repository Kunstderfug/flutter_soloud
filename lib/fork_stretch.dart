/// fork: Signalsmith Stretch in the web build's WASM module, for GPhil's
/// tempo-curve playback. Native builds stretch through the app's own
/// bridges, so on native `ForkStretch.isAvailable` is always false.
/// See FORK_MAINTENANCE.md.
library;

export 'src/fork/fork_stretch_stub.dart'
    if (dart.library.js_interop) 'src/fork/fork_stretch_web.dart';

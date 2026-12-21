// fork: the web binding deletes a stream's globalThis callbacks when the
// stream is disposed (FORK_MAINTENANCE.md, "Web time stretch"). Run with
// `flutter test --platform chrome`; natively the test is empty.
import 'stream_callbacks_binding_test_ffi.dart'
    if (dart.library.js_interop) 'stream_callbacks_binding_test_web.dart';

void main() {
  registerStreamCallbacksBindingTests();
}

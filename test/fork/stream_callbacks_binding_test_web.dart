import 'dart:js_interop_unsafe';

import 'package:flutter_soloud/src/bindings/bindings_player_web.dart';
import 'package:flutter_soloud/src/bindings/js_extension.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:flutter_soloud/src/sound_hash.dart';
import 'package:test/test.dart';

const _names = [
  'dartOnBufferingCallback_',
  'dartOnMetadataCallback_',
  'dartOnMoreDataIsNeededCallback_',
  'dartOnAudioDurationCallback_',
];

/// Which of the stream [hash]'s callbacks are on `globalThis`.
List<String> _published(int hash) => [
      for (final name in _names)
        if (globalThis.has('$name$hash')) name,
    ];

/// A module that hands out [hash] for every new stream.
void _fakeModule(int hash) {
  jsEval('''
    globalThis.Module_soloud = {
      _malloc: () => 8,
      _free: () => {},
      getValue: () => $hash,
      _setBufferStream: () => 0,
      _setPullBufferStream: () => 0,
      _disposeSound: () => {},
      _disposeAllSound: () => {},
      _deinit: () => {},
      _getEngineGeneration: () => 1,
    };
  ''');
}

int _bufferStream(FlutterSoLoudWeb bindings) => bindings
    .setBufferStream(
      1 << 20,
      BufferingType.preserved,
      0.5,
      44100,
      2,
      0,
      (isBuffering, handle, time) {},
      (metadata) {},
    )
    .soundHash
    .hash;

int _pullStream(FlutterSoLoudWeb bindings) => bindings
    .setPullBufferStream(
      1 << 20,
      0.5,
      44100,
      2,
      0,
      1 << 16,
      (isBuffering, handle, time) {},
      (metadata) {},
      (offset) {},
      (duration) {},
    )
    .soundHash
    .hash;

void registerStreamCallbacksBindingTests() {
  test('disposeSound deletes the stream callbacks', () {
    _fakeModule(701);
    final bindings = FlutterSoLoudWeb();
    final hash = _bufferStream(bindings);
    expect(_published(hash), _names.sublist(0, 2));

    bindings.disposeSound(SoundHash.fromValue(hash));
    expect(_published(hash), isEmpty);
    // What the C++ side does with a late event: nothing to call.
    jsEval('''
      if (typeof globalThis['dartOnBufferingCallback_$hash'] === 'function') {
        throw new Error('a disposed stream callback is still published');
      }
    ''');
  });

  test('disposeAllSound deletes every stream callback', () {
    _fakeModule(702);
    final bindings = FlutterSoLoudWeb();
    final hash = _pullStream(bindings);
    expect(_published(hash), _names);

    bindings.disposeAllSound();
    expect(_published(hash), isEmpty);
  });

  test('deinit deletes every stream callback', () {
    _fakeModule(703);
    final bindings = FlutterSoLoudWeb();
    final hash = _pullStream(bindings);
    expect(_published(hash), _names);

    bindings.deinit();
    expect(_published(hash), isEmpty);
  });

  test('a new stream with the same hash drops callbacks it does not set', () {
    _fakeModule(704);
    final bindings = FlutterSoLoudWeb();
    final hash = _pullStream(bindings);
    expect(_published(hash), _names);

    // The same hash again, now with only the two buffer-stream callbacks.
    expect(_bufferStream(bindings), hash);
    expect(_published(hash), _names.sublist(0, 2));
    bindings.disposeSound(SoundHash.fromValue(hash));
    expect(_published(hash), isEmpty);
  });
}

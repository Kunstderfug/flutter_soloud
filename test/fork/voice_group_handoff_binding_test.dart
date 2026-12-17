@TestOn('browser')
library;

import 'package:flutter_soloud/src/bindings/bindings_player_web.dart';
import 'package:flutter_soloud/src/bindings/js_extension.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:flutter_soloud/src/sound_handle.dart';
import 'package:test/test.dart';

/// Replaces the engine with one that keeps the arguments of the handoff and
/// returns [result].
void _fakeEngine({required int result, int address = 64}) {
  jsEval('''
    globalThis.handoff = { heap: {}, freed: [] };
    const module = globalThis.Module_soloud = globalThis.Module_soloud || {};
    module._malloc = (bytes) => {
      globalThis.handoff.bytes = bytes;
      return $address;
    };
    module._free = (ptr) => globalThis.handoff.freed.push(ptr);
    module.setValue = (ptr, value, type) => {
      globalThis.handoff.heap[ptr] = type + ':' + value;
    };
    module._handoffVoiceGroups = (...args) => {
      globalThis.handoff.args = args;
      return $result;
    };
  ''');
}

void _expectJs(String condition) {
  jsEval('''
    if (!($condition)) {
      throw new Error(JSON.stringify(globalThis.handoff));
    }
  ''');
}

void main() {
  test('web binding passes both lists in one block and frees it', () {
    _fakeEngine(result: PlayerErrors.noError.value);

    final error = FlutterSoLoudWeb().handoffVoiceGroups(
      const [SoundHandle(17), SoundHandle(0xffffe001)],
      const [SoundHandle(19)],
      const Duration(milliseconds: 250),
    );

    expect(error, PlayerErrors.noError);
    _expectJs('globalThis.handoff.bytes === 12');
    _expectJs("globalThis.handoff.heap[64] === 'i32:17'");
    _expectJs("globalThis.handoff.heap[68] === 'i32:4294959105'");
    _expectJs("globalThis.handoff.heap[72] === 'i32:19'");
    _expectJs("JSON.stringify(globalThis.handoff.args) === '[64,2,72,1,0.25]'");
    _expectJs("JSON.stringify(globalThis.handoff.freed) === '[64]'");
  });

  test('web binding maps a rejection and frees the lists', () {
    _fakeEngine(result: PlayerErrors.soundHandleNotFound.value);

    final error = FlutterSoLoudWeb().handoffVoiceGroups(
      const [SoundHandle(17)],
      const [SoundHandle(19)],
      Duration.zero,
    );

    expect(error, PlayerErrors.soundHandleNotFound);
    _expectJs("JSON.stringify(globalThis.handoff.freed) === '[64]'");
  });

  test('web binding reports a failed allocation without a handoff', () {
    _fakeEngine(result: PlayerErrors.noError.value, address: 0);

    final error = FlutterSoLoudWeb().handoffVoiceGroups(
      const [SoundHandle(17)],
      const [SoundHandle(19)],
      Duration.zero,
    );

    expect(error, PlayerErrors.outOfMemory);
    _expectJs('globalThis.handoff.args === undefined');
  });
}

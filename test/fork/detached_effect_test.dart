// ignore_for_file: experimental_member_use

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

class _Effect with DetachedEffect {
  bool disposed = false;

  int _address(int value) => disposed ? throw StateError('disposed') : value;

  @override
  int get callbackAddress => _address(11);

  @override
  int get userDataAddress => _address(22);

  @override
  void reset({bool offline = false}) {}
}

class _Slot implements CustomFilterSlot {
  _Slot({this.active = false, this.refuses = false, this.soundHash});

  bool active;
  final bool refuses;
  final List<String> calls = [];

  @override
  final SoundHash? soundHash;

  @override
  int get index => active ? 0 : -1;

  @override
  void activate({int? index, Duration fade = Duration.zero}) {
    active = true;
    calls.add('activate');
  }

  @override
  Future<void> deactivate({Duration fade = Duration.zero}) async {
    active = false;
    calls.add('deactivate');
  }

  @override
  void setNativeCallback({
    int callbackAddress = 0,
    int userdataAddress = 0,
    String? webJsFunctionName,
  }) {
    if (refuses) {
      throw StateError('refused');
    }
    calls.add('bind $callbackAddress $userdataAddress');
  }

  @override
  dynamic noSuchMethod(Invocation invocation) => super.noSuchMethod(invocation);
}

void main() {
  test('one effect runs in one slot after another', () {
    final effect = _Effect();
    final first = _Slot();
    final second = _Slot(active: true);
    effect
      ..attachTo(first)
      ..attachTo(second);
    expect(first.calls, ['activate', 'bind 11 22']);
    expect(second.calls, ['bind 11 22']);
  });

  test('a slot that refuses the effect is left as it was', () {
    final fresh = _Slot(refuses: true);
    expect(() => _Effect().attachTo(fresh), throwsStateError);
    expect(fresh.active, isFalse);

    final running = _Slot(active: true, refuses: true);
    expect(() => _Effect().attachTo(running), throwsStateError);
    expect(running.active, isTrue);
  });

  test('a disposed effect and the slot of one sound change nothing', () {
    final slot = _Slot();
    expect(() => (_Effect()..disposed = true).attachTo(slot), throwsStateError);
    expect(slot.calls, isEmpty);

    final sound = _Slot(soundHash: SoundHash.random());
    expect(() => _Effect().attachTo(sound), throwsArgumentError);
    expect(sound.calls, isEmpty);
  });
}

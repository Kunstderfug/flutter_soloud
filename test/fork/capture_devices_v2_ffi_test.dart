// listCaptureDevicesV2 at the native boundary: the caller's capacity is
// respected, the names are the caller's to free, and null arguments are
// refused. Works with any number of input devices, also none.
@TestOn('vm')
library;

import 'dart:ffi' as ffi;

import 'package:ffi/ffi.dart';
import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_soloud/src/bindings/flutter_soloud_ffigen.dart'
    as native;
import 'package:test/test.dart';

const _guard = 0xabcdef;

typedef _List = ({
  List<String> names,
  List<int> ids,
  List<int> isDefault,
  List<int> channels,
  int available,
});

/// Lists into arrays of [capacity] entries, each with one guard entry after
/// them that must stay as it was.
_List _list(int capacity) => using((arena) {
  final names = arena<ffi.Pointer<ffi.Char>>(capacity + 1);
  final ids = arena<ffi.UnsignedInt>(capacity + 1);
  final isDefault = arena<ffi.UnsignedInt>(capacity + 1);
  final channels = arena<ffi.UnsignedInt>(capacity + 1);
  final count = arena<ffi.UnsignedInt>();
  final available = arena<ffi.UnsignedInt>();
  names[capacity] = ffi.Pointer.fromAddress(_guard);
  ids[capacity] = _guard;
  isDefault[capacity] = _guard;
  channels[capacity] = _guard;

  expect(
    native.listCaptureDevicesV2(
      names,
      ids,
      isDefault,
      channels,
      capacity,
      count,
      available,
    ),
    native.PlayerErrors.noError,
  );
  final n = count.value;
  expect(n, lessThanOrEqualTo(capacity));
  final result = (
    names: [for (var i = 0; i < n; i++) names[i].cast<Utf8>().toDartString()],
    ids: [for (var i = 0; i < n; i++) ids[i]],
    isDefault: [for (var i = 0; i < n; i++) isDefault[i]],
    channels: [for (var i = 0; i < n; i++) channels[i]],
    available: available.value,
  );
  native.freeListCaptureDevicesV2(names, n);
  for (var i = 0; i < n; i++) {
    expect(names[i], ffi.nullptr);
  }
  // Freed names are cleared, so freeing again is harmless.
  native.freeListCaptureDevicesV2(names, n);
  expect(names[capacity].address, _guard);
  expect(ids[capacity], _guard);
  expect(isDefault[capacity], _guard);
  expect(channels[capacity], _guard);
  return result;
});

void main() {
  test('writes no more than the capacity and says how many there are', () {
    final all = _list(64);
    expect(all.available, all.names.length);
    expect(all.channels, everyElement(inInclusiveRange(0, 2)));
    expect(all.isDefault, everyElement(inInclusiveRange(0, 1)));
    for (final capacity in {0, 1, all.available}) {
      final some = _list(capacity);
      expect(some.available, all.available);
      expect(some.names, all.names.take(capacity));
      expect(some.ids, all.ids.take(capacity));
    }
    // ignore: avoid_print
    print('input devices: ${all.names.length}, channels ${all.channels}');
  });

  test('the same devices as listCaptureDevices, with their channels', () {
    final v1 = SoLoud.instance.listCaptureDevices();
    final v2 = SoLoud.instance.listCaptureDevicesV2();
    expect(v2.map((d) => (d.id, d.name)), v1.map((d) => (d.id, d.name)));
    expect(v2.map((d) => d.isDefault), v1.map((d) => d.isDefault));
    expect(v1.map((d) => d.nativeChannels), everyElement(0));
  });

  test('null arguments are refused', () {
    using((arena) {
      final n = arena<ffi.UnsignedInt>();
      expect(
        native.listCaptureDevicesV2(
          ffi.nullptr,
          ffi.nullptr,
          ffi.nullptr,
          ffi.nullptr,
          4,
          n,
          n,
        ),
        native.PlayerErrors.nullPointer,
      );
      expect(
        native.listCaptureDevicesV2(
          ffi.nullptr,
          ffi.nullptr,
          ffi.nullptr,
          ffi.nullptr,
          0,
          ffi.nullptr,
          n,
        ),
        native.PlayerErrors.nullPointer,
      );
    });
    native.freeListCaptureDevicesV2(ffi.nullptr, 3);
  });
}

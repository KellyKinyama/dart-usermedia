// Audio playback through the native usermedia_ffi shim (speaker.cc):
// WASAPI on Windows, AAudio on Android, ALSA on Linux.

import 'dart:ffi';
import 'dart:typed_data';

import 'package:ffi/ffi.dart';

import '../ffi/loader.dart';

typedef _OpenC = Pointer<Void> Function(Int32, Int32);
typedef _OpenD = Pointer<Void> Function(int, int);
typedef _WriteC = Int32 Function(Pointer<Void>, Pointer<Uint8>, Int32);
typedef _WriteD = int Function(Pointer<Void>, Pointer<Uint8>, int);
typedef _BufferedC = Int32 Function(Pointer<Void>);
typedef _BufferedD = int Function(Pointer<Void>);
typedef _CloseC = Void Function(Pointer<Void>);
typedef _CloseD = void Function(Pointer<Void>);

class _SpeakerBindings {
  _SpeakerBindings(DynamicLibrary lib)
    : open = lib.lookupFunction<_OpenC, _OpenD>('um_speaker_open'),
      write = lib.lookupFunction<_WriteC, _WriteD>('um_speaker_write'),
      buffered = lib.lookupFunction<_BufferedC, _BufferedD>(
        'um_speaker_buffered',
      ),
      close = lib.lookupFunction<_CloseC, _CloseD>('um_speaker_close');

  final Pointer<Void> Function(int, int) open;
  final int Function(Pointer<Void>, Pointer<Uint8>, int) write;
  final int Function(Pointer<Void>) buffered;
  final void Function(Pointer<Void>) close;
}

/// Plays interleaved PCM16 on the default audio output device.
///
/// [write] never blocks: it queues as many whole frames as fit in the
/// device buffer (~200 ms) and returns how many were accepted, so it is
/// safe to call from a UI or network event loop. Feed it at the media rate
/// and drop what doesn't fit (or wait for [bufferedFrames] to drain).
class AudioPlayer {
  AudioPlayer._(this._b, this._handle, this.sampleRate, this.channels);

  /// Opens the default output for [sampleRate] Hz, [channels] channels.
  /// Throws [StateError] when no output is available (or on unsupported
  /// platforms).
  factory AudioPlayer({int sampleRate = 48000, int channels = 1}) {
    final b = _SpeakerBindings(userMediaLibrary());
    final h = b.open(sampleRate, channels);
    if (h == nullptr) {
      throw StateError('failed to open audio output');
    }
    return AudioPlayer._(b, h, sampleRate, channels);
  }

  final _SpeakerBindings _b;
  final Pointer<Void> _handle;
  final int sampleRate;
  final int channels;
  Pointer<Uint8> _buf = nullptr;
  int _bufLen = 0;
  bool _closed = false;

  /// Queues [pcm] (interleaved samples). Returns frames accepted; fewer
  /// than `pcm.length ~/ channels` means the device buffer is full.
  int write(Int16List pcm) {
    if (_closed) throw StateError('AudioPlayer is closed');
    final bytes = pcm.lengthInBytes;
    if (bytes == 0) return 0;
    if (bytes > _bufLen) {
      if (_buf != nullptr) calloc.free(_buf);
      _buf = calloc<Uint8>(bytes);
      _bufLen = bytes;
    }
    _buf
        .asTypedList(bytes)
        .setAll(0, pcm.buffer.asUint8List(pcm.offsetInBytes, bytes));
    final n = _b.write(_handle, _buf, bytes);
    if (n < 0) throw StateError('audio output write failed');
    return n ~/ (2 * channels);
  }

  /// Frames queued but not yet played.
  int get bufferedFrames {
    if (_closed) return 0;
    final n = _b.buffered(_handle);
    return n < 0 ? 0 : n;
  }

  void close() {
    if (_closed) return;
    _closed = true;
    _b.close(_handle);
    if (_buf != nullptr) calloc.free(_buf);
  }
}

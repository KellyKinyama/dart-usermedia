@Tags(['native', 'speaker'])
library;

import 'dart:math';
import 'dart:typed_data';

import 'package:dart_usermedia/dart_usermedia.dart';
import 'package:test/test.dart';

/// Real audio playback over the native shim. Requires the built library and
/// an output device; skips itself when none can be opened.
///   dart test -t speaker
void main() {
  test('queues PCM16 without blocking and reports buffered frames', () {
    final AudioPlayer player;
    try {
      player = AudioPlayer(sampleRate: 48000, channels: 1);
    } on StateError {
      markTestSkipped('no audio output device');
      return;
    }
    addTearDown(player.close);

    // 2 s of a quiet 440 Hz tone — more than the ~200 ms device buffer.
    final tone = Int16List(96000);
    for (var i = 0; i < tone.length; i++) {
      tone[i] = (sin(2 * pi * 440 * i / 48000) * 2000).round();
    }

    final sw = Stopwatch()..start();
    final accepted = player.write(tone);
    sw.stop();

    // Non-blocking: only what fits is taken, immediately.
    expect(accepted, greaterThan(0));
    expect(accepted, lessThan(tone.length));
    expect(sw.elapsedMilliseconds, lessThan(100));
    expect(player.bufferedFrames, greaterThan(0));

    // A full buffer accepts nothing more right away.
    expect(player.write(Int16List.sublistView(tone, accepted)), lessThan(4800));
  });
}

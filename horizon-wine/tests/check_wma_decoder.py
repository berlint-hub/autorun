#!/usr/bin/env python3
"""Host check of the WMA decoder behind wmadmod (source/wma_unix.c), which
XACT's and XAudio2's xWMA and the Windows Media reader end in.

    check_wma_decoder.py [--keep]

Built for this machine against the two FFmpeg builds of tests/media_host.py
(see check_media_parser.py for what that needs): the second writes WMA 1 and 2
files that hold a tone and decodes them itself, and tests/wma_decoder.c pushes
their blocks, one or several at once, and reads the sound into buffers of
several sizes:

  - every sample is within a step of the one the other build decodes;
  - after a flush the same blocks give the same sound;
  - a block that cannot be decoded costs the sound it held and nothing else.

FFmpeg has no encoder for WMA Pro and Lossless, so those are not played here.
"""
import array
import shutil
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_media_parser as parser_check  # noqa: E402
import media_host  # noqa: E402

parser_check.NAME = 'check_wma_decoder'
fail, must = parser_check.fail, parser_check.must

test = parser_check.horizon / 'tests/wma_decoder.c'

# name: encoder, rate, channels, bit rate.
FILES = {'music.wav': ('wmav2', 44100, 2, '96k'), 'voice.wav': ('wmav1', 22050, 1, '32k'),
         'low.wav': ('wmav2', 16000, 1, '24k')}
# Blocks pushed at once, the size of the buffer read into.
WAYS = ((1, 65536), (1, 1000), (3, 4096), (64, 300))


def samples(path):
    data = array.array('h')
    data.frombytes(path.read_bytes())
    if sys.byteorder == 'big':
        data.byteswap()
    return data


def main():
    keep = '--keep' in sys.argv[1:]
    if set(sys.argv[1:]) - {'--keep'}:
        fail('check_wma_decoder.py [--keep]')
    ship, tool = media_host.folders()
    folder = Path(tempfile.mkdtemp(prefix='wma-', dir=str(media_host.host_folder())))
    runs = 0
    try:
        program = parser_check.build_test(ship, folder, test)
        quiet = [tool / 'bin/ffmpeg', '-hide_banner', '-loglevel', 'error', '-y']
        for name, (codec, rate, channels, bits) in FILES.items():
            path, wanted = folder / name, folder / (name + '.pcm')
            must(quiet + ['-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=%d' % rate, '-t', '3',
                          '-ac', str(channels), '-c:a', codec, '-b:a', bits, path], 'writing ' + name)
            must(quiet + ['-i', path, '-c:a', 'pcm_s16le', '-f', 's16le', wanted], 'decoding ' + name)
            expected = samples(wanted)
            for blocks, buffer in WAYS:
                for depth in (16, 32):
                    out = folder / 'out.pcm'
                    must([program, path, out, str(blocks), str(buffer), str(depth)],
                         '%s, %d blocks at once into %d bytes, %d bits' % (name, blocks, buffer, depth))
                    runs += 1
                    if depth != 16:
                        continue
                    got = samples(out)
                    if abs(len(got) - len(expected)) > 2 * 2048 * channels:
                        fail('%s: %d samples, the other build has %d' % (name, len(got), len(expected)))
                    worst = max(abs(a - b) for a, b in zip(got, expected))
                    if worst > 1:
                        fail('%s: a sample is %d away from the other build\'s' % (name, worst))
    finally:
        if not keep:
            shutil.rmtree(folder, ignore_errors=True)
    print('wma decoder: %d runs passed: WMA 1 and 2 as FFmpeg decodes them, one and more blocks at once, buffers of '
          'any size, flushed and played again, and with a block that cannot be decoded' % runs)


if __name__ == '__main__':
    main()

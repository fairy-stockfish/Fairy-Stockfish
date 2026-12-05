# Creates valid and broken training data files (.fsf) for the tests of the trainer library.
# Usage: mkfsf.py <output directory>
# Files named *_<variant>.fsf are for that variant, the others for chess.
import os, random, struct, sys
out = sys.argv[1]
random.seed(1)

def header(variant='chess', size=None, magic=b'FSFTRAIN', version=2):
    text = ('variant=%s\n' % variant).encode()
    return magic + struct.pack('<II', version, len(text) if size is None else size) + text

def record(fen, score=10, result=0, flags=0, ply=1, move='e2e4'):
    f = fen.encode() if isinstance(fen, str) else fen
    m = move.encode() if isinstance(move, str) else move
    return struct.pack('<H', len(f)) + f + struct.pack('<hbBHB', score, result, flags, ply, len(m)) + m

good = ['rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1',
        'r1bqkbnr/pppp1ppp/2n5/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R w KQkq - 2 3',
        '8/8/8/4k3/8/8/4K3/8 w - - 0 1']
bad = ['', ' ', 'x', 'rnbqkbnr', '8/8/8/8/8/8/8/8 w - - 0 1',
       'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR', 'kkkkkkkk/kkkkkkkk/8/8/8/8/KKKKKKKK/KKKKKKKK w - - 0 1',
       'QQQQQQQQ/QQQQQQQQ/QQQQQQQQ/QQQQQQQQ/QQQQQQQQ/QQQQQQQQ/QQQQQQQQ/QQQQQQQK w - - 0 1',
       '9/9/9/9/9/9/9/9/9 w - - 0 1', '99999999999999999999/8 w - - 0 1', '8/8/8/8/8/8/8/8/8/8/8/8/8/8 w - - 0 1',
       'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR[' + 'Q' * 300 + '] w KQkq - 0 1',
       'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq z9 0 1', 'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR x KQkq - 0 1',
       'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - -5 -1', 'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 99999999999 1',
       'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1 3+3 extra fields here',
       'rheakaehr/9/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/9/RHEAKAEHR w - - 0 1',
       '+P+P+P/8/8/8/8/8/8/8 w - - 0 1', '~~~~/8 w - - 0 1', '8/8/8/8/8/8/8/8[' + 'K' * 70 + 'k' * 70 + '] w - - 0 1',
       '\x00\xff\x80garbage', 'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1' + ' ' * 1000]
for i in range(100):
    bad.append(''.join(random.choice('rnbqkpRNBQKP12345678/ []~+-wb') for _ in range(random.randint(1, 100))))

def write(name, data):
    open(os.path.join(out, name), 'wb').write(data)

base = header() + b''.join(record(f) for f in good * 50)
write('good.fsf', base)
write('badfen.fsf', header() + b''.join(record(f) for f in (good + bad) * 3))
write('badrecords.fsf', header() + b''.join(record(good[0], score=s, result=r, move=m) for s, r, m in
      [(32767, 1, ''), (-32768, -1, 'zzzz'), (0, 127, 'e9e10'), (0, -128, 'a1'), (100, 2, 'e2e4' * 60), (5, 0, b'\xff\xfe')]))
write('emptyfile.fsf', b'')
write('magiconly.fsf', b'FSFTRAIN')
write('badmagic.fsf', header(magic=b'FSFTRAIX') + base[len(header()):])
write('badversion.fsf', header(version=1) + base[len(header()):])
write('hugeheader.fsf', header(size=0xFFFFFFF0) + base[len(header()):])
write('wrongvariant.fsf', header('xiangqi') + record('rheakaehr/9/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/9/RHEAKAEHR w - - 0 1') * 20)
write('hugefenlen.fsf', header() + struct.pack('<H', 65535) + b'a' * 100)
for i in range(30):
    cut = random.randint(0, len(base))
    write('trunc%02d.fsf' % i, base[:cut])
for i in range(30):
    b = bytearray(base)
    for _ in range(random.randint(1, 50)):
        b[random.randrange(len(b))] = random.randrange(256)
    write('flip%02d.fsf' % i, bytes(b))

# More pieces in hand than the features can encode
zh = ['rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR[] w KQkq - 0 1',
      'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR[' + 'Q' * 20 + '] w KQkq - 0 1',
      'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR[' + 'Q' * 300 + 'q' * 300 + 'P' * 300 + '] w KQkq - 0 1']
write('pockets_crazyhouse.fsf', header('crazyhouse') + b''.join(record(f) for f in zh * 5))

# Only positions that are discarded, which a cyclic stream must not read forever
write('allskipped.fsf', header() + b''.join(record(f, flags=2) for f in good * 10))
write('allbad.fsf', header() + b''.join(record(f) for f in bad[:5] * 10))

# Compressed data: the same records as good.fsf, also in several gzip members,
# and broken compressed files that must be rejected without crashing
import gzip
write('goodgz.fsf', gzip.compress(base, 6))
write('goodgzmulti.fsf.gz', gzip.compress(base[:1000], 1) + gzip.compress(base[1000:], 9) + gzip.compress(b'', 6))
write('goodgzstored.fsf.gz', gzip.compress(base, 0))
gz = gzip.compress(base, 9)
for i in range(30):
    write('gztrunc%02d.fsf' % i, gz[:random.randint(0, len(gz))])
for i in range(30):
    b = bytearray(gz)
    for _ in range(random.randint(1, 20)):
        b[random.randrange(len(b))] = random.randrange(256)
    write('gzflip%02d.fsf' % i, bytes(b))

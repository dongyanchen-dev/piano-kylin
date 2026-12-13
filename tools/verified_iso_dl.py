#!/usr/bin/env python3
"""Download an ISO over HTTP with BitTorrent piece-hash verification.

The Kylin share server is fronted by several backends and parallel range
requests have produced silently mixed files.  The .torrent file carries a
SHA-1 for every 1 MiB piece, so we can keep the HTTP speed, verify every
piece, and re-fetch only the pieces that came back wrong.

The output file is also repaired in place: existing pieces that verify are
kept, bad/missing pieces are downloaded again.
"""
import argparse
import hashlib
import os
import ssl
import sys
import threading
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor, as_completed


def bdecode(data):
    def dec(i):
        c = data[i:i + 1]
        if c == b'i':
            j = data.index(b'e', i)
            return int(data[i + 1:j]), j + 1
        if c == b'l':
            i += 1
            out = []
            while data[i:i + 1] != b'e':
                v, i = dec(i)
                out.append(v)
            return out, i + 1
        if c == b'd':
            i += 1
            out = {}
            while data[i:i + 1] != b'e':
                k, i = dec(i)
                v, i = dec(i)
                out[k] = v
            return out, i + 1
        if c.isdigit():
            j = data.index(b':', i)
            n = int(data[i:j])
            return data[j + 1:j + 1 + n], j + 1 + n
        raise ValueError('bad bencode at %d: %r' % (i, c))
    value, _ = dec(0)
    return value


class Downloader:
    def __init__(self, url, out, total, piece_len, pieces, threads, chunk_mib, retries):
        self.url = url
        self.out = out
        self.total = total
        self.piece_len = piece_len
        self.pieces = pieces
        self.threads = threads
        self.chunk = chunk_mib * 1024 * 1024
        self.retries = retries
        self.lock = threading.Lock()
        self.done_bytes = 0
        self.started = time.time()
        self.ctx = ssl._create_unverified_context()

    def n_pieces(self):
        return (self.total + self.piece_len - 1) // self.piece_len

    def piece_len_at(self, index):
        start = index * self.piece_len
        return min(self.piece_len, self.total - start)

    def verify_range(self, f, start, end):
        """Return the list of bad piece indexes in [start, end)."""
        bad = []
        first = start // self.piece_len
        last = (end - 1) // self.piece_len
        for index in range(first, last + 1):
            offset = index * self.piece_len
            length = self.piece_len_at(index)
            f.seek(offset)
            data = f.read(length)
            if len(data) != length or hashlib.sha1(data).digest() != self.pieces[index]:
                bad.append(index)
        return bad

    def fetch(self, start, end):
        req = urllib.request.Request(self.url, headers={'Range': 'bytes=%d-%d' % (start, end - 1),
                                                        'User-Agent': 'piano-kylin/1.0'})
        with urllib.request.urlopen(req, timeout=120, context=self.ctx) as r:
            if r.status != 206:
                raise RuntimeError('server ignored Range (status %s)' % r.status)
            content_range = r.headers.get('Content-Range', '')
            if not content_range.startswith('bytes %d-' % start):
                raise RuntimeError('unexpected Content-Range: %s' % content_range)
            data = r.read()
        if len(data) != end - start:
            raise RuntimeError('short read: wanted %d, got %d' % (end - start, len(data)))
        return data

    def write(self, start, data):
        with open(self.out, 'r+b', buffering=0) as f:
            f.seek(start)
            f.write(data)

    def verify_piece(self, index, data):
        return hashlib.sha1(data).digest() == self.pieces[index]

    def fetch_piece(self, index):
        offset = index * self.piece_len
        length = self.piece_len_at(index)
        for attempt in range(1, self.retries + 1):
            try:
                data = self.fetch(offset, offset + length)
                if self.verify_piece(index, data):
                    return data
            except Exception as exc:
                if attempt == self.retries:
                    raise RuntimeError('piece %d failed: %s' % (index, exc))
            time.sleep(min(attempt, 5))
        raise RuntimeError('piece %d still bad after %d retries' % (index, self.retries))

    def run_segment(self, start, end):
        first = start // self.piece_len
        last = (end - 1) // self.piece_len
        for attempt in range(1, self.retries + 1):
            try:
                data = bytearray(self.fetch(start, end))
            except Exception as exc:
                if attempt == self.retries:
                    raise
                time.sleep(min(attempt, 5))
                continue
            fixed = 0
            for index in range(first, last + 1):
                offset = index * self.piece_len
                length = self.piece_len_at(index)
                local = offset - start
                piece = bytes(data[local:local + length])
                if len(piece) != length or not self.verify_piece(index, piece):
                    data[local:local + length] = self.fetch_piece(index)
                    fixed += 1
            self.write(start, bytes(data))
            with self.lock:
                self.done_bytes += len(data)
                elapsed = max(time.time() - self.started, 0.001)
                print('  %6.1f MiB  (%.1f MiB/s)  %d-%d  fixed=%d' %
                      (self.done_bytes / 1048576.0, self.done_bytes / 1048576.0 / elapsed,
                       start, end, fixed), flush=True)
            return
        raise RuntimeError('segment %d-%d failed' % (start, end))



def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--torrent', required=True)
    ap.add_argument('--url', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--threads', type=int, default=8)
    ap.add_argument('--chunk-mib', type=int, default=48)
    ap.add_argument('--retries', type=int, default=8)
    ap.add_argument('--sha256', default='')
    args = ap.parse_args()

    meta = bdecode(open(args.torrent, 'rb').read())
    info = meta[b'info']
    total = info[b'length']
    piece_len = info[b'piece length']
    raw = info[b'pieces']
    pieces = [raw[i:i + 20] for i in range(0, len(raw), 20)]

    if not os.path.exists(args.out) or os.path.getsize(args.out) != total:
        print('creating %s (%d bytes)' % (args.out, total), flush=True)
        with open(args.out, 'wb') as f:
            f.truncate(total)

    dl = Downloader(args.url, args.out, total, piece_len, pieces,
                    args.threads, args.chunk_mib, args.retries)
    print('checking existing pieces...', flush=True)
    with open(args.out, 'r+b', buffering=0) as f:
        bad = dl.verify_range(f, 0, total)
    if not bad:
        print('all pieces already verified', flush=True)
    else:
        print('%d/%d pieces need download' % (len(bad), dl.n_pieces()), flush=True)
        ranges = []
        start = bad[0]
        prev = bad[0]
        limit = args.chunk_mib * 1024 * 1024 // piece_len
        for index in bad[1:]:
            if index != prev + 1 or (index - start) >= limit:
                ranges.append((start, prev))
                start = index
            prev = index
        ranges.append((start, prev))
        jobs = []
        for first, last in ranges:
            begin = first * piece_len
            end = min((last + 1) * piece_len, total)
            while begin < end:
                stop = min(begin + dl.chunk, end)
                jobs.append((begin, stop))
                begin = stop
        with ThreadPoolExecutor(max_workers=args.threads) as pool:
            futures = [pool.submit(dl.run_segment, a, b) for a, b in jobs]
            for future in as_completed(futures):
                future.result()

    print('verifying every piece...', flush=True)
    with open(args.out, 'rb') as f:
        bad = dl.verify_range(f, 0, total)
    if bad:
        raise SystemExit('still bad pieces: %s' % bad[:10])

    if args.sha256:
        print('verifying full sha256...', flush=True)
        h = hashlib.sha256()
        with open(args.out, 'rb') as f:
            for block in iter(lambda: f.read(16 << 20), b''):
                h.update(block)
        actual = h.hexdigest()
        if actual != args.sha256:
            raise SystemExit('sha256 mismatch: %s != %s' % (actual, args.sha256))
        print('sha256 ok: %s' % actual, flush=True)
    print('done: %s' % args.out, flush=True)


if __name__ == '__main__':
    main()

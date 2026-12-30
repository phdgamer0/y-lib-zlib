# Zlib: compression for y--

zlib for y--: deflate in the zlib, gzip and raw formats; whole buffers, streaming objects and files; crc32 and adler32.

Install: `yenv install zlib` (needs the zlib development package: `zlib1g-dev`, `zlib-devel`, `zlib`). On Windows nothing needs installing: the build downloads zlib 1.4 and links it statically.

- **Whole buffers**: `Zlib.compress(data, level?, format?, strategy?, dictionary?) -> bytes` and `Zlib.decompress(data, format?, max_size?, dictionary?) -> bytes`. `data` is `bytes` or a `str` (its UTF-8 bytes). `Zlib.Format`: `ZLIB` (default for compress), `GZIP`, `RAW`, `AUTO` (decompress only: zlib or gzip by the header, default). Levels `-1` to `9` (`Zlib.Level`), `Zlib.Strategy`.
- **Size limit**: decompression stops with `RangeError` once the output is larger than `max_size` (default 64 MiB, `Zlib.DEFAULT_MAX_SIZE`). A few kilobytes can inflate to gigabytes; the limit is always on, and `max_size` must be positive.
- **Errors**: corrupt or cut-short data and data after the end of the stream raise `ValueError` with zlib's message; concatenated gzip members are joined.
- **Streams**: `Zlib.Compressor(level?, format?, strategy?, dictionary?)` with `write`, `flush(Zlib.Flush.SYNC)`, `finish`, `reset`; `Zlib.Decompressor(format?, max_size?, dictionary?)` with `write` (any piece size), `is_finished`, `unused_data` (what followed the stream), `reset`. The limit counts the whole stream.
- **Files**: `Zlib.compress_file(source, dest, level?, format?)` (gzip by default) and `Zlib.decompress_file(source, dest, format?, max_size?)`; a failed or over-limit decompression removes the partial output.
- **Checksums**: `crc32`, `adler32` (continue with the previous value as `start`), `crc32_combine`, `adler32_combine`.
- Not offered: gzip header fields (name, mtime, comment), `deflateParams`, and `bytes` inside lists (the language has no `list[bytes]` natively).
- The exact compressed bytes depend on the zlib build (zlib and zlib-ng differ); they always decode.

```ymm
import Zlib

define function main(): {
    let packed = Zlib.compress("hello hello hello hello", 9, Zlib.Format.GZIP)
    println(packed[0], packed[1], Zlib.decompress(packed).to_str())
    let c = Zlib.Compressor()
    let blob = c.write("stream ") + c.write("in pieces") + c.finish()
    println(Zlib.decompress(blob, Zlib.Format.ZLIB, 100).to_str(), Zlib.crc32("123456789"))
}
```

Tests: `bash ../y-lib-kit/libtest.sh . ../y---lang`.

## Code of other projects

On Windows, when no zlib package is installed, the DLL contains zlib 1.4, linked statically. On Linux and macOS it links the zlib of the system and contains none.

- zlib 1.4. zlib licence: [LICENSE](https://github.com/madler/zlib/blob/v1.4/LICENSE).

CMake downloads it from its release and checks its SHA-256.

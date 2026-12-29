// Zlib for y--: deflate and inflate in the zlib, gzip and raw formats; whole buffers, streaming objects, files,
// crc32 and adler32. Every decompression has a size limit: a few bytes can inflate to gigabytes.
#include "ymmlib.hpp"
#include <cstdio>
#include <zlib.h>
using namespace ymmlib;

namespace {

const long long DEFAULT_LIMIT = 64LL << 20;
const size_t CHUNK = 1 << 16;
const size_t SLICE = 1u << 28; // avail_in is 32 bits: feed zlib in slices

const long long F_ZLIB = 0, F_GZIP = 1, F_RAW = 2, F_AUTO = 3;

int wbitsOf(long long f, bool inflating, const std::string &fn, int l, int c) {
	switch (f) {
	case F_ZLIB: return 15;
	case F_GZIP: return 31;
	case F_RAW: return -15;
	case F_AUTO:
		if (inflating)
			return 47; // zlib or gzip, told by the header
		throw ValueError(fn + ": Format.AUTO is for decompression only", l, c);
	default: throw ValueError(fn + ": unknown format " + std::to_string(f), l, c);
	}
}

// the bytes of a bytes value or a str
std::string inputOf(const Value &v) {
	if (v.type == ValueType::STRING)
		return v.asString();
	const auto &d = static_cast<BytesObject *>(v.ref.get())->data;
	return std::string(d.begin(), d.end());
}
Value bytesOut(const std::string &s) { return Value::Bytes(std::vector<uint8_t>(s.begin(), s.end())); }

const char *zname(int rc) {
	switch (rc) {
	case Z_OK: return "Z_OK";
	case Z_STREAM_END: return "Z_STREAM_END";
	case Z_NEED_DICT: return "Z_NEED_DICT";
	case Z_ERRNO: return "Z_ERRNO";
	case Z_STREAM_ERROR: return "Z_STREAM_ERROR";
	case Z_DATA_ERROR: return "Z_DATA_ERROR";
	case Z_MEM_ERROR: return "Z_MEM_ERROR";
	case Z_BUF_ERROR: return "Z_BUF_ERROR";
	case Z_VERSION_ERROR: return "Z_VERSION_ERROR";
	default: return "Z_?";
	}
}
[[noreturn]] void zfail(int rc, const char *msg, const std::string &fn, int l, int c) {
	std::string text = fn + ": " + (msg ? msg : zname(rc)) + " (" + zname(rc) + ")";
	if (rc == Z_MEM_ERROR)
		throw MemoryError(text, l, c);
	if (rc == Z_DATA_ERROR || rc == Z_NEED_DICT || rc == Z_BUF_ERROR)
		throw ValueError(text, l, c);
	throw ValueError(text, l, c);
}

struct Deflater {
	z_stream zs;
	bool finished = false;
	Deflater(int level, int wbits, int strategy, const std::string &fn, int l, int c) {
		memset(&zs, 0, sizeof zs);
		int rc = deflateInit2(&zs, level, Z_DEFLATED, wbits, 8, strategy);
		if (rc != Z_OK)
			zfail(rc, zs.msg, fn, l, c);
	}
	~Deflater() { deflateEnd(&zs); }
	void dict(const std::string &d, const std::string &fn, int l, int c) {
		int rc = deflateSetDictionary(&zs, (const Bytef *)d.data(), (uInt)d.size());
		if (rc != Z_OK)
			zfail(rc, zs.msg, fn, l, c);
	}
	// compress n bytes and append what comes out
	void feed(const char *p, size_t n, int flush, std::string &out, const std::string &fn, int l, int c) {
		size_t off = 0;
		std::vector<char> buf(CHUNK);
		do {
			size_t take = std::min(n - off, SLICE);
			zs.next_in = (Bytef *)(p + off);
			zs.avail_in = (uInt)take;
			off += take;
			int f = off < n ? Z_NO_FLUSH : flush;
			do {
				zs.next_out = (Bytef *)buf.data();
				zs.avail_out = (uInt)buf.size();
				int rc = deflate(&zs, f);
				if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
					zfail(rc, zs.msg, fn, l, c);
				out.append(buf.data(), buf.size() - zs.avail_out);
			} while (zs.avail_out == 0);
		} while (off < n);
		if (flush == Z_FINISH)
			finished = true;
	}
};

struct Inflater {
	z_stream zs;
	long long limit, produced = 0;
	bool ended = false; // the stream's end was read
	std::string unused;  // input after the end
	std::string dictionary;
	int wbits;
	bool opened = false;
	Inflater(int wb, long long lim, const std::string &dict, const std::string &fn, int l, int c) : limit(lim), dictionary(dict), wbits(wb) {
		memset(&zs, 0, sizeof zs);
		int rc = inflateInit2(&zs, wbits);
		if (rc != Z_OK)
			zfail(rc, zs.msg, fn, l, c);
		opened = true;
		if (wbits < 0 && !dictionary.empty())
			setDict(fn, l, c);
	}
	~Inflater() { inflateEnd(&zs); }
	void setDict(const std::string &fn, int l, int c) {
		int rc = inflateSetDictionary(&zs, (const Bytef *)dictionary.data(), (uInt)dictionary.size());
		if (rc != Z_OK)
			zfail(rc, zs.msg, fn, l, c);
	}
	void restart(const std::string &fn, int l, int c) {
		int rc = inflateReset(&zs);
		if (rc != Z_OK)
			zfail(rc, zs.msg, fn, l, c);
		ended = false;
		if (wbits < 0 && !dictionary.empty())
			setDict(fn, l, c);
	}
	// decompress n bytes, append the output; after the end of the stream, what is left is `unused`
	void feed(const char *p, size_t n, std::string &out, const std::string &fn, int l, int c) {
		if (ended) {
			unused.append(p, n);
			return;
		}
		std::vector<char> buf(CHUNK);
		size_t off = 0;
		while (off < n && !ended) {
			size_t take = std::min(n - off, SLICE);
			zs.next_in = (Bytef *)(p + off);
			zs.avail_in = (uInt)take;
			off += take;
			do {
				zs.next_out = (Bytef *)buf.data();
				zs.avail_out = (uInt)buf.size();
				int rc = inflate(&zs, Z_NO_FLUSH);
				if (rc == Z_NEED_DICT) {
					if (dictionary.empty())
						zfail(rc, "the data needs a preset dictionary (give dictionary)", fn, l, c);
					setDict(fn, l, c);
					continue;
				}
				size_t got = buf.size() - zs.avail_out;
				produced += (long long)got;
				if (produced > limit)
					throw RangeError(fn + ": the decompressed data is larger than the limit of " + std::to_string(limit) + " bytes (max_size)", l, c);
				out.append(buf.data(), got);
				if (rc == Z_STREAM_END) {
					ended = true;
					break;
				}
				if (rc == Z_BUF_ERROR && zs.avail_in == 0)
					break; // needs more input
				if (rc != Z_OK && rc != Z_BUF_ERROR)
					zfail(rc, zs.msg, fn, l, c);
			} while (zs.avail_in > 0 || zs.avail_out == 0);
			if (ended) {
				unused.assign((const char *)zs.next_in, zs.avail_in);
				unused.append(p + off, n - off);
				off = n;
			}
		}
	}
};

long long limitArg(Args &a, size_t i, const std::string &fn) {
	if (!a.has(i))
		return DEFAULT_LIMIT;
	if (a.i(i) <= 0)
		throw ValueError(fn + ": max_size must be a positive number of bytes", a.line, a.col);
	return a.i(i);
}
std::string dictArg(Args &a, size_t i) { return a.has(i) ? inputOf(a.v(i)) : std::string(); }

int levelArg(Args &a, size_t i, const std::string &fn) {
	if (!a.has(i))
		return Z_DEFAULT_COMPRESSION;
	if (a.i(i) < -1 || a.i(i) > 9)
		throw ValueError(fn + ": level must be -1 (default) or 0 to 9, got " + std::to_string(a.i(i)), a.line, a.col);
	return (int)a.i(i);
}

// the whole stream: gzip members may follow each other; anything else after the end is an error
std::string inflateAll(const std::string &in, int wbits, long long limit, const std::string &dict, const std::string &fn, int l, int c) {
	Inflater inf(wbits, limit, dict, fn, l, c);
	std::string out;
	inf.feed(in.data(), in.size(), out, fn, l, c);
	while (inf.ended && !inf.unused.empty() && inf.unused.size() >= 2 && (unsigned char)inf.unused[0] == 0x1f && (unsigned char)inf.unused[1] == 0x8b && wbits > 15) {
		std::string rest = inf.unused;
		inf.unused.clear();
		inf.restart(fn, l, c);
		inf.feed(rest.data(), rest.size(), out, fn, l, c);
	}
	if (!inf.ended)
		throw ValueError(fn + ": the compressed data is cut short (Z_BUF_ERROR)", l, c);
	if (!inf.unused.empty())
		throw ValueError(fn + ": " + std::to_string(inf.unused.size()) + " byte(s) of data after the end of the compressed stream", l, c);
	return out;
}

struct Fp {
	FILE *f;
	~Fp() {
		if (f)
			fclose(f);
	}
};

} // namespace

extern "C" void YlangLoadModule(std::shared_ptr<Env> env, const std::vector<std::string> &symbols) {
	Module m(env, symbols, "Zlib", "Compression with zlib: deflate in the zlib, gzip and raw formats, whole buffers and streams, crc32 and adler32.");
	m.version("0.1.0");
	m.enumeration("Format", "The container around the deflate data. AUTO (decompression only) reads a zlib or gzip header.", {{"ZLIB", F_ZLIB}, {"GZIP", F_GZIP}, {"RAW", F_RAW}, {"AUTO", F_AUTO}});
	m.enumeration("Level", "Names for the compression level (any int from -1 to 9 is accepted).", {{"DEFAULT", -1}, {"NONE", 0}, {"FASTEST", 1}, {"BEST", 9}});
	m.enumeration("Strategy", "How the compressor searches for matches.", {{"DEFAULT", Z_DEFAULT_STRATEGY}, {"FILTERED", Z_FILTERED}, {"HUFFMAN_ONLY", Z_HUFFMAN_ONLY}, {"RLE", Z_RLE}, {"FIXED", Z_FIXED}});
	m.enumeration("Flush", "How much a Compressor.flush() makes the reader able to decode.", {{"SYNC", Z_SYNC_FLUSH}, {"FULL", Z_FULL_FLUSH}, {"BLOCK", Z_BLOCK}});
	m.value("DEFAULT_MAX_SIZE", Value::Int(DEFAULT_LIMIT), "int", "The decompression size limit when max_size is not given (64 MiB).");

	m.fn("compress", {{"data", "bytes | str"}, {"level?", "int"}, {"format?", "Format"}, {"strategy?", "Strategy"}, {"dictionary?", "bytes | str"}}, "bytes", "Compress a buffer (a str is taken as its UTF-8 bytes). level -1 to 9 (default -1), format ZLIB (default), GZIP or RAW.", [](Args &a) {
		std::string fn = "Zlib.compress", in = inputOf(a.v(0)), out, dict = dictArg(a, 4);
		int wb = wbitsOf(a.has(2) ? a.i(2) : F_ZLIB, false, fn, a.line, a.col);
		Deflater d(levelArg(a, 1, fn), wb, a.has(3) ? (int)a.i(3) : Z_DEFAULT_STRATEGY, fn, a.line, a.col);
		if (!dict.empty())
			d.dict(dict, fn, a.line, a.col);
		d.feed(in.data(), in.size(), Z_FINISH, out, fn, a.line, a.col);
		return bytesOut(out);
	});
	m.fn("decompress", {{"data", "bytes | str"}, {"format?", "Format"}, {"max_size?", "int"}, {"dictionary?", "bytes | str"}}, "bytes", "Decompress a whole buffer. format defaults to AUTO (zlib or gzip header). Raises ValueError for corrupt, cut-short data or data after the stream's end, RangeError when the result would be larger than max_size (default 64 MiB). Concatenated gzip members are joined.", [](Args &a) {
		std::string fn = "Zlib.decompress";
		int wb = wbitsOf(a.has(1) ? a.i(1) : F_AUTO, true, fn, a.line, a.col);
		return bytesOut(inflateAll(inputOf(a.v(0)), wb, limitArg(a, 2, fn), dictArg(a, 3), fn, a.line, a.col));
	});
	m.fn("compress_bound", {{"size", "int"}}, "int", "An upper bound of the compressed size of size bytes (zlib format).", [](Args &a) { return Value::Int((long long)compressBound((uLong)a.i(0))); });
	m.fn("crc32", {{"data", "bytes | str"}, {"start?", "int"}}, "int", "CRC-32 of the data; pass the previous result as start to continue over more data.", [](Args &a) {
		std::string in = inputOf(a.v(0));
		uLong c = a.has(1) ? (uLong)(a.i(1) & 0xffffffffLL) : crc32(0L, Z_NULL, 0);
		for (size_t off = 0; off < in.size(); off += SLICE)
			c = crc32(c, (const Bytef *)in.data() + off, (uInt)std::min(in.size() - off, SLICE));
		return Value::Int((long long)c);
	});
	m.fn("adler32", {{"data", "bytes | str"}, {"start?", "int"}}, "int", "Adler-32 of the data; pass the previous result as start to continue (the first start is 1).", [](Args &a) {
		std::string in = inputOf(a.v(0));
		uLong c = a.has(1) ? (uLong)(a.i(1) & 0xffffffffLL) : adler32(0L, Z_NULL, 0);
		for (size_t off = 0; off < in.size(); off += SLICE)
			c = adler32(c, (const Bytef *)in.data() + off, (uInt)std::min(in.size() - off, SLICE));
		return Value::Int((long long)c);
	});
	m.fn("crc32_combine", {{"crc1", "int"}, {"crc2", "int"}, {"length2", "int"}}, "int", "The CRC-32 of two pieces joined, from their CRCs and the length of the second.", [](Args &a) {
		return Value::Int((long long)crc32_combine((uLong)a.i(0), (uLong)a.i(1), (z_off_t)a.i(2)));
	});
	m.fn("adler32_combine", {{"adler1", "int"}, {"adler2", "int"}, {"length2", "int"}}, "int", "The Adler-32 of two pieces joined, from their checksums and the length of the second.", [](Args &a) {
		return Value::Int((long long)adler32_combine((uLong)a.i(0), (uLong)a.i(1), (z_off_t)a.i(2)));
	});
	m.fn("compress_file", {{"source", "str"}, {"dest", "str"}, {"level?", "int"}, {"format?", "Format"}}, "int", "Compress a file into another (replaced; GZIP unless a format is given). Returns the size written.", [](Args &a) {
		std::string fn = "Zlib.compress_file";
		Fp in{fopen(a.s(0).c_str(), "rb")};
		if (!in.f)
			throw FileNotFoundError(fn + ": cannot open '" + a.s(0) + "'", a.line, a.col);
		int wb = wbitsOf(a.has(3) ? a.i(3) : F_GZIP, false, fn, a.line, a.col);
		Deflater d(levelArg(a, 2, fn), wb, Z_DEFAULT_STRATEGY, fn, a.line, a.col);
		Fp out{fopen(a.s(1).c_str(), "wb")};
		if (!out.f)
			throw IOError(fn + ": cannot write '" + a.s(1) + "'", a.line, a.col);
		long long total = 0;
		std::vector<char> buf(CHUNK);
		for (;;) {
			size_t n = fread(buf.data(), 1, buf.size(), in.f);
			std::string piece;
			d.feed(buf.data(), n, n < buf.size() ? Z_FINISH : Z_NO_FLUSH, piece, fn, a.line, a.col);
			if (!piece.empty() && fwrite(piece.data(), 1, piece.size(), out.f) != piece.size())
				throw IOError(fn + ": writing '" + a.s(1) + "' failed", a.line, a.col);
			total += (long long)piece.size();
			if (n < buf.size())
				break;
		}
		if (ferror(in.f))
			throw IOError(fn + ": reading '" + a.s(0) + "' failed", a.line, a.col);
		return Value::Int(total);
	});
	m.fn("decompress_file", {{"source", "str"}, {"dest", "str"}, {"format?", "Format"}, {"max_size?", "int"}}, "int", "Decompress a file into another (replaced; the format is detected). The size limit applies; on any error the partial output file is removed. Returns the size written.", [](Args &a) {
		std::string fn = "Zlib.decompress_file";
		Fp in{fopen(a.s(0).c_str(), "rb")};
		if (!in.f)
			throw FileNotFoundError(fn + ": cannot open '" + a.s(0) + "'", a.line, a.col);
		int wb = wbitsOf(a.has(2) ? a.i(2) : F_AUTO, true, fn, a.line, a.col);
		Inflater inf(wb, limitArg(a, 3, fn), "", fn, a.line, a.col);
		Fp out{fopen(a.s(1).c_str(), "wb")};
		if (!out.f)
			throw IOError(fn + ": cannot write '" + a.s(1) + "'", a.line, a.col);
		auto bail = [&](auto &&thrower) {
			fclose(out.f);
			out.f = nullptr;
			remove(a.s(1).c_str());
			thrower();
		};
		long long total = 0;
		std::vector<char> buf(CHUNK);
		try {
			for (;;) {
				size_t n = fread(buf.data(), 1, buf.size(), in.f);
				std::string piece;
				inf.feed(buf.data(), n, piece, fn, a.line, a.col);
				if (!piece.empty() && fwrite(piece.data(), 1, piece.size(), out.f) != piece.size())
					throw IOError(fn + ": writing '" + a.s(1) + "' failed", a.line, a.col);
				total += (long long)piece.size();
				if (inf.ended && wb > 15 && inf.unused.size() >= 2 && (unsigned char)inf.unused[0] == 0x1f && (unsigned char)inf.unused[1] == 0x8b) {
					std::string rest = inf.unused;
					inf.unused.clear();
					inf.restart(fn, a.line, a.col);
					std::string more;
					inf.feed(rest.data(), rest.size(), more, fn, a.line, a.col);
					if (!more.empty() && fwrite(more.data(), 1, more.size(), out.f) != more.size())
						throw IOError(fn + ": writing '" + a.s(1) + "' failed", a.line, a.col);
					total += (long long)more.size();
				}
				if (n < buf.size())
					break;
			}
			if (!inf.ended)
				throw ValueError(fn + ": the compressed data is cut short (Z_BUF_ERROR)", a.line, a.col);
			if (!inf.unused.empty())
				throw ValueError(fn + ": data after the end of the compressed stream", a.line, a.col);
		} catch (LangError &) {
			bail([] {});
			throw;
		}
		return Value::Int(total);
	});
	m.fn("version", {}, "str", "The version of the zlib library in use.", [](Args &) { return Value::String(zlibVersion()); });

	// ---- streaming ----
	Class &C = m.cls("Compressor", "A compression stream: feed it pieces with write(), end with finish().");
	C.resource([](void *p) { delete static_cast<Deflater *>(p); });
	C.ctor({{"level?", "int"}, {"format?", "Format"}, {"strategy?", "Strategy"}, {"dictionary?", "bytes | str"}}, "Start a stream (level -1 to 9, format ZLIB by default).", [](Args &a) -> void * {
		std::string fn = "Zlib.Compressor";
		int wb = wbitsOf(a.has(1) ? a.i(1) : F_ZLIB, false, fn, a.line, a.col);
		auto *d = new Deflater(levelArg(a, 0, fn), wb, a.has(2) ? (int)a.i(2) : Z_DEFAULT_STRATEGY, fn, a.line, a.col);
		try {
			std::string dict = dictArg(a, 3);
			if (!dict.empty())
				d->dict(dict, fn, a.line, a.col);
		} catch (...) {
			delete d;
			throw;
		}
		return d;
	});
	auto open = [](Args &a, const std::string &fn) -> Deflater & {
		Deflater &d = *a.handle<Deflater>();
		if (d.finished)
			throw ValueError(fn + ": the stream is finished; call reset() to start another", a.line, a.col);
		return d;
	};
	C.method("write", {{"data", "bytes | str"}}, "bytes", "Compress a piece. Returns the output that is ready (it may be empty: the compressor holds data back until it has enough).", [open](Args &a) {
		Deflater &d = open(a, "Zlib.Compressor.write");
		std::string in = inputOf(a.v(0)), out;
		d.feed(in.data(), in.size(), Z_NO_FLUSH, out, "Zlib.Compressor.write", a.line, a.col);
		return bytesOut(out);
	});
	C.method("flush", {{"mode?", "Flush"}}, "bytes", "Force out everything written so far so a reader can decode it (SYNC by default; costs some compression).", [open](Args &a) {
		Deflater &d = open(a, "Zlib.Compressor.flush");
		std::string out;
		d.feed("", 0, a.has(0) ? (int)a.i(0) : Z_SYNC_FLUSH, out, "Zlib.Compressor.flush", a.line, a.col);
		return bytesOut(out);
	});
	C.method("finish", {}, "bytes", "End the stream: the rest of the output, with the trailer. After it only reset() works.", [open](Args &a) {
		Deflater &d = open(a, "Zlib.Compressor.finish");
		std::string out;
		d.feed("", 0, Z_FINISH, out, "Zlib.Compressor.finish", a.line, a.col);
		return bytesOut(out);
	});
	C.method("reset", {}, "None", "Forget everything and start a new stream with the same settings.", [](Args &a) {
		Deflater &d = *a.handle<Deflater>();
		int rc = deflateReset(&d.zs);
		if (rc != Z_OK)
			zfail(rc, d.zs.msg, "Zlib.Compressor.reset", a.line, a.col);
		d.finished = false;
		return Value::None();
	});
	C.method("is_finished", {}, "bool", "True after finish().", [](Args &a) { return Value::Bool(a.handle<Deflater>()->finished); });
	C.method("total_in", {}, "int", "Bytes taken in so far.", [](Args &a) { return Value::Int((long long)a.handle<Deflater>()->zs.total_in); });
	C.method("total_out", {}, "int", "Bytes put out so far.", [](Args &a) { return Value::Int((long long)a.handle<Deflater>()->zs.total_out); });

	Class &D = m.cls("Decompressor", "A decompression stream: feed it pieces with write(); it stops at the end of the stream and keeps what follows.");
	D.resource([](void *p) { delete static_cast<Inflater *>(p); });
	D.ctor({{"format?", "Format"}, {"max_size?", "int"}, {"dictionary?", "bytes | str"}}, "Start a stream (format AUTO by default). max_size limits the total output (default 64 MiB).", [](Args &a) -> void * {
		std::string fn = "Zlib.Decompressor";
		int wb = wbitsOf(a.has(0) ? a.i(0) : F_AUTO, true, fn, a.line, a.col);
		return new Inflater(wb, limitArg(a, 1, fn), dictArg(a, 2), fn, a.line, a.col);
	});
	D.method("write", {{"data", "bytes | str"}}, "bytes", "Decompress a piece; returns the output that is ready. After the end of the stream, further input goes to unused_data(). Raises ValueError for corrupt data, RangeError past max_size.", [](Args &a) {
		Inflater &d = *a.handle<Inflater>();
		std::string in = inputOf(a.v(0)), out;
		d.feed(in.data(), in.size(), out, "Zlib.Decompressor.write", a.line, a.col);
		return bytesOut(out);
	});
	D.method("is_finished", {}, "bool", "True once the end of the stream was read.", [](Args &a) { return Value::Bool(a.handle<Inflater>()->ended); });
	D.method("unused_data", {}, "bytes", "The input that came after the end of the stream.", [](Args &a) { return bytesOut(a.handle<Inflater>()->unused); });
	D.method("reset", {}, "None", "Forget everything and start a new stream with the same settings.", [](Args &a) {
		Inflater &d = *a.handle<Inflater>();
		d.restart("Zlib.Decompressor.reset", a.line, a.col);
		d.produced = 0;
		d.unused.clear();
		return Value::None();
	});
	D.method("total_in", {}, "int", "Bytes taken in so far.", [](Args &a) { return Value::Int((long long)a.handle<Inflater>()->zs.total_in); });
	D.method("total_out", {}, "int", "Bytes put out so far.", [](Args &a) { return Value::Int((long long)a.handle<Inflater>()->zs.total_out); });
	m.finish();
}

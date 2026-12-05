/*
  Fairy-Stockfish, a UCI chess variant playing engine derived from Stockfish
  Copyright (C) 2018-2026 Fabian Fichter

  Fairy-Stockfish is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Fairy-Stockfish is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

// Decompression of gzip files (RFC 1951, RFC 1952) for reading training data.
//
// It depends only on the C++ standard library, so that compressed training data
// can be read on every platform without an external library such as zlib.
// GzipStreamBuf is a stream buffer that inflates a gzip stream read from another
// stream. Files of several concatenated gzip members are supported. On corrupt
// data or a checksum mismatch the stream ends, so that a reader of the stream
// sees the same as for a truncated file.

#ifndef FSF_GZIP_READER_H_INCLUDED
#define FSF_GZIP_READER_H_INCLUDED

#include <array>
#include <cstdint>
#include <cstring>
#include <istream>
#include <streambuf>
#include <vector>

namespace Stockfish::Training {

class GzipStreamBuf: public std::streambuf {
   public:
    explicit GzipStreamBuf(std::istream& source) :
        in(source),
        inBuf(1 << 16),
        outBuf(Window + Chunk) {}

    GzipStreamBuf(const GzipStreamBuf&)            = delete;
    GzipStreamBuf& operator=(const GzipStreamBuf&) = delete;

    // Whether the data was corrupt (as opposed to having ended regularly)
    bool failed() const { return state == Failed; }

    static bool is_gzip(const unsigned char* bytes) { return bytes[0] == 0x1F && bytes[1] == 0x8B; }

   protected:
    int_type underflow() override {
        if (gptr() < egptr())
            return traits_type::to_int_type(*gptr());

        // Keep the last Window bytes for back references
        std::size_t keep = std::min(pos, Window);
        std::memmove(outBuf.data(), outBuf.data() + pos - keep, keep);
        pos               = keep;
        checksummed       = keep;
        std::size_t start = pos;

        inflate();

        if (pos == start)
            return traits_type::eof();
        setg(outBuf.data() + start, outBuf.data() + start, outBuf.data() + pos);
        return traits_type::to_int_type(*gptr());
    }

   private:
    static constexpr std::size_t Window   = 1 << 15;
    static constexpr std::size_t Chunk    = 1 << 16;
    static constexpr int         FastBits = 10;
    static constexpr int         MaxBits  = 15;

    struct Huffman {
        std::uint16_t                            count[MaxBits + 1];
        std::uint16_t                            symbol[288];
        std::array<std::uint16_t, 1 << FastBits> fast;  // (length << 9) | symbol, 0 if longer

        // Builds the canonical code from the code lengths. Returns false if over-subscribed.
        bool build(const std::uint8_t* lengths, int n) {
            std::memset(count, 0, sizeof(count));
            fast.fill(0);
            for (int s = 0; s < n; ++s)
                count[lengths[s]]++;
            count[0] = 0;
            int left = 1;
            for (int len = 1; len <= MaxBits; ++len)
            {
                left = 2 * left - count[len];
                if (left < 0)
                    return false;
            }
            std::uint16_t offset[MaxBits + 2] = {};
            for (int len = 1; len <= MaxBits; ++len)
                offset[len + 1] = std::uint16_t(offset[len] + count[len]);
            for (int s = 0; s < n; ++s)
                if (lengths[s])
                    symbol[offset[lengths[s]]++] = std::uint16_t(s);

            // Table of the codes up to FastBits, indexed by the bits in stream order
            unsigned code = 0, index = 0;
            for (int len = 1; len <= FastBits; ++len)
            {
                for (int i = 0; i < count[len]; ++i, ++code, ++index)
                {
                    unsigned reversed = 0;
                    for (int b = 0; b < len; ++b)
                        reversed |= ((code >> b) & 1) << (len - 1 - b);
                    for (unsigned j = reversed; j < (1u << FastBits); j += 1u << len)
                        fast[j] = std::uint16_t((len << 9) | symbol[index]);
                }
                code <<= 1;
            }
            return true;
        }
    };

    enum State {
        MemberHeader,
        BlockHeader,
        Stored,
        Codes,
        Copy,
        Trailer,
        Finished,
        Failed
    };

    // Input

    int next_byte() {
        if (inPos == inLen)
        {
            in.read(inBuf.data(), std::streamsize(inBuf.size()));
            inLen = std::size_t(in.gcount());
            inPos = 0;
            if (!inLen)
                return -1;
        }
        return static_cast<unsigned char>(inBuf[inPos++]);
    }

    bool need(int n) {
        while (bitCnt < n)
        {
            int c = next_byte();
            if (c < 0)
                return false;
            bitBuf |= std::uint64_t(c) << bitCnt;
            bitCnt += 8;
        }
        return true;
    }

    bool bits(int n, unsigned& v) {
        if (!need(n))
            return false;
        v = unsigned(bitBuf & ((std::uint64_t(1) << n) - 1));
        bitBuf >>= n;
        bitCnt -= n;
        return true;
    }

    void align() {
        bitBuf >>= bitCnt % 8;
        bitCnt -= bitCnt % 8;
    }

    bool decode(const Huffman& h, int& sym) {
        need(FastBits);  // Fewer bits at the end of the input are handled below
        unsigned e = h.fast[bitBuf & ((1u << FastBits) - 1)];
        if (e && int(e >> 9) <= bitCnt)
        {
            sym = int(e & 511);
            bitBuf >>= e >> 9;
            bitCnt -= int(e >> 9);
            return true;
        }
        // Bit by bit for longer codes
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= MaxBits; ++len)
        {
            unsigned b;
            if (!bits(1, b))
                return false;
            code |= int(b);
            int c = h.count[len];
            if (code - c < first)
            {
                sym = h.symbol[index + code - first];
                return true;
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return false;
    }

    // Gzip member structure

    bool read_member_header() {
        unsigned id1, id2, method, flags, v;
        if (!bits(8, id1) || !bits(8, id2) || id1 != 0x1F || id2 != 0x8B || !bits(8, method)
            || method != 8 || !bits(8, flags) || (flags & 0xE0))
            return false;
        for (int i = 0; i < 6; ++i)  // Time, extra flags, operating system
            if (!bits(8, v))
                return false;
        if (flags & 4)  // Extra field
        {
            unsigned len;
            if (!bits(16, len))
                return false;
            while (len--)
                if (!bits(8, v))
                    return false;
        }
        for (unsigned flag : {8u, 16u})  // File name, comment
            if (flags & flag)
                do
                    if (!bits(8, v))
                        return false;
                while (v);
        if (flags & 2)  // Header checksum
            if (!bits(16, v))
                return false;
        crc   = 0xFFFFFFFFu;
        size  = 0;
        final = false;
        return true;
    }

    bool read_dynamic_tables() {
        static constexpr std::uint8_t Order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                   11, 4,  12, 3, 13, 2, 14, 1, 15};
        unsigned                      nlen, ndist, ncode;
        if (!bits(5, nlen) || !bits(5, ndist) || !bits(4, ncode))
            return false;
        nlen += 257;
        ndist += 1;
        ncode += 4;
        if (nlen > 286 || ndist > 30)
            return false;

        std::uint8_t lengths[320] = {};
        for (unsigned i = 0; i < ncode; ++i)
        {
            unsigned v;
            if (!bits(3, v))
                return false;
            lengths[Order[i]] = std::uint8_t(v);
        }
        if (!lencode.build(lengths, 19))
            return false;

        unsigned i = 0;
        while (i < nlen + ndist)
        {
            int sym;
            if (!decode(lencode, sym))
                return false;
            if (sym < 16)
            {
                lengths[i++] = std::uint8_t(sym);
                continue;
            }
            unsigned     repeat, v;
            std::uint8_t len = 0;
            if (sym == 16)
            {
                if (i == 0 || !bits(2, v))
                    return false;
                len    = lengths[i - 1];
                repeat = 3 + v;
            }
            else if (sym == 17)
            {
                if (!bits(3, v))
                    return false;
                repeat = 3 + v;
            }
            else
            {
                if (!bits(7, v))
                    return false;
                repeat = 11 + v;
            }
            if (i + repeat > nlen + ndist)
                return false;
            while (repeat--)
                lengths[i++] = len;
        }
        if (!lengths[256])  // The end of block code is required
            return false;
        return lencode.build(lengths, int(nlen)) && distcode.build(lengths + nlen, int(ndist));
    }

    void set_fixed_tables() {
        std::uint8_t lengths[288 + 30];
        std::memset(lengths, 8, 144);
        std::memset(lengths + 144, 9, 112);
        std::memset(lengths + 256, 7, 24);
        std::memset(lengths + 280, 8, 8);
        std::memset(lengths + 288, 5, 30);
        lencode.build(lengths, 288);
        distcode.build(lengths + 288, 30);
    }

    // Decompresses until the output buffer is full or the data ends
    void inflate() {
        static constexpr std::uint16_t LengthBase[29] = {
          3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr std::uint8_t LengthExtra[29] = {
          0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr std::uint16_t DistBase[30] = {
          1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
          193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr std::uint8_t DistExtra[30] = {0, 0, 0,  0,  1,  1,  2,  2,  3,  3,
                                                       4, 4, 5,  5,  6,  6,  7,  7,  8,  8,
                                                       9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

        char* const out = outBuf.data();

        while (pos < outBuf.size() && state != Finished && state != Failed)
        {
            switch (state)
            {
            case MemberHeader :
                state = read_member_header() ? BlockHeader : Failed;
                break;

            case BlockHeader : {
                if (final)
                {
                    state = Trailer;
                    break;
                }
                unsigned last, type;
                if (!bits(1, last) || !bits(2, type))
                {
                    state = Failed;
                    break;
                }
                final = last;
                if (type == 0)
                {
                    unsigned len, nlen;
                    align();
                    if (!bits(16, len) || !bits(16, nlen) || len != (~nlen & 0xFFFF))
                        state = Failed;
                    else
                    {
                        copyLen = len;
                        state   = Stored;
                    }
                }
                else if (type == 1)
                {
                    set_fixed_tables();
                    state = Codes;
                }
                else if (type == 2)
                    state = read_dynamic_tables() ? Codes : Failed;
                else
                    state = Failed;
                break;
            }

            case Stored :
                while (copyLen && pos < outBuf.size())
                {
                    unsigned v;
                    if (!bits(8, v))
                    {
                        state = Failed;
                        break;
                    }
                    out[pos++] = char(v);
                    copyLen--;
                }
                if (!copyLen && state == Stored)
                    state = BlockHeader;
                break;

            case Codes : {
                int sym;
                while (pos < outBuf.size())
                {
                    if (!decode(lencode, sym))
                    {
                        state = Failed;
                        break;
                    }
                    if (sym < 256)
                    {
                        out[pos++] = char(sym);
                        continue;
                    }
                    if (sym == 256)
                    {
                        state = BlockHeader;
                        break;
                    }
                    sym -= 257;
                    unsigned extra, dsym;
                    if (sym >= 29 || !bits(LengthExtra[sym], extra))
                    {
                        state = Failed;
                        break;
                    }
                    copyLen = LengthBase[sym] + extra;
                    if (!decode(distcode, sym) || sym >= 30 || !bits(DistExtra[sym], dsym))
                    {
                        state = Failed;
                        break;
                    }
                    copyDist = DistBase[sym] + dsym;
                    if (copyDist > pos)
                    {
                        state = Failed;
                        break;
                    }
                    state = Copy;
                    break;
                }
                break;
            }

            case Copy :
                // Byte by byte, since source and destination may overlap
                while (copyLen && pos < outBuf.size())
                {
                    out[pos] = out[pos - copyDist];
                    pos++;
                    copyLen--;
                }
                if (!copyLen)
                    state = Codes;
                break;

            case Trailer : {
                update_checksum();
                unsigned expectedCrc, expectedSize;
                align();
                if (!bits(32, expectedCrc) || !bits(32, expectedSize)
                    || expectedCrc != (crc ^ 0xFFFFFFFFu) || expectedSize != size)
                {
                    state = Failed;
                    break;
                }
                // Another member may follow
                state = need(8) ? MemberHeader : Finished;
                break;
            }

            default :
                break;
            }
        }
        update_checksum();
    }

    // Includes the output since the last update in the checksum of the member
    void update_checksum() {
        static const std::array<std::uint32_t, 256> table = [] {
            std::array<std::uint32_t, 256> t{};
            for (std::uint32_t i = 0; i < 256; ++i)
            {
                std::uint32_t c = i;
                for (int k = 0; k < 8; ++k)
                    c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                t[i] = c;
            }
            return t;
        }();
        for (std::size_t i = checksummed; i < pos; ++i)
            crc = table[(crc ^ static_cast<unsigned char>(outBuf[i])) & 0xFF] ^ (crc >> 8);
        size += std::uint32_t(pos - checksummed);
        checksummed = pos;
    }

    std::istream&     in;
    std::vector<char> inBuf;
    std::size_t       inPos = 0, inLen = 0;
    std::uint64_t     bitBuf = 0;
    int               bitCnt = 0;

    std::vector<char> outBuf;
    std::size_t       pos         = 0;  // End of the output in outBuf
    std::size_t       checksummed = 0;  // End of the output included in the checksum

    State         state = MemberHeader;
    bool          final = false;
    Huffman       lencode, distcode;
    std::size_t   copyLen = 0, copyDist = 0;
    std::uint32_t crc = 0xFFFFFFFFu, size = 0;
};

}  // namespace Stockfish::Training

#endif  // #ifndef FSF_GZIP_READER_H_INCLUDED

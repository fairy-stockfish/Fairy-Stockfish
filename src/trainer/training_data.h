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

// Training data format of Fairy-Stockfish (version 2).
//
// The format stores positions as FEN strings, so that it encodes the whole game
// state of every variant (walls, check counts, promoted pieces, gates, pockets,
// and anything the FEN of a variant learns to express in the future) without
// knowing about the rules. Together with gzip_reader.h it depends only on the C++
// standard library, so that data generators can include it as is.
//
// Files may be compressed with gzip (e.g. gzip, 7-Zip or Python's gzip module),
// which the reader detects by the content, whatever the file name.
//
// File layout (all integers little endian):
//   char[8]  magic "FSFTRAIN"
//   uint32   format version (2)
//   uint32   length of the header text
//   char[]   header text, lines of key=value (at least "variant=<name>")
//   records until the end of the file:
//     uint16 length of the FEN, char[] FEN
//     int16  score of the side to move in centipawns (VALUE_NONE: no score)
//     int8   game result for the side to move: 1 win, 0 draw, -1 loss
//     uint8  flags (see RecordFlags)
//     uint16 game ply
//     uint8  length of the move, char[] move played or best move in UCI notation

#ifndef FSF_TRAINING_DATA_H_INCLUDED
#define FSF_TRAINING_DATA_H_INCLUDED

#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>

#include "gzip_reader.h"

namespace Stockfish::Training {

constexpr char          Magic[8]      = {'F', 'S', 'F', 'T', 'R', 'A', 'I', 'N'};
constexpr std::uint32_t FormatVersion = 2;
constexpr std::uint32_t MaxHeaderSize = 1 << 20;  // Sanity limit for reading

enum RecordFlags : std::uint8_t {
    FLAG_NONE  = 0,
    FLAG_IN_PV = 1,  // The move is the best move of the search, not a random one
    FLAG_SKIP  = 2,  // The position should not be used for training
};

struct Record {
    std::string   fen;
    std::int16_t  score  = 0;
    std::int8_t   result = 0;
    std::uint8_t  flags  = FLAG_NONE;
    std::uint16_t ply    = 0;
    std::string   move;
};

using Header = std::map<std::string, std::string>;

namespace Detail {

template<typename T>
inline void write_le(std::ostream& os, T v) {
    for (std::size_t i = 0; i < sizeof(T); ++i)
        os.put(char((std::uint64_t(v) >> (8 * i)) & 0xFF));
}

template<typename T>
inline bool read_le(std::istream& is, T& v) {
    unsigned char b[sizeof(T)];
    if (!is.read(reinterpret_cast<char*>(b), sizeof(T)))
        return false;
    std::uint64_t u = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i)
        u |= std::uint64_t(b[i]) << (8 * i);
    v = T(u);
    return true;
}

}  // namespace Detail

class Writer {
   public:
    Writer() = default;
    Writer(const std::string& filename, const Header& header, bool append = false) {
        open(filename, header, append);
    }

    // Opens a file. When appending to an existing file, its header is kept.
    bool open(const std::string& filename, const Header& header, bool append = false) {
        bool exists = false;
        if (append)
        {
            std::ifstream in(filename, std::ios::binary);
            exists = bool(in) && in.peek() != std::ifstream::traits_type::eof();
        }
        stream.open(filename, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
        if (!stream)
            return false;
        if (!exists)
        {
            std::string text;
            for (const auto& [key, value] : header)
                text += key + "=" + value + "\n";
            stream.write(Magic, sizeof(Magic));
            Detail::write_le<std::uint32_t>(stream, FormatVersion);
            Detail::write_le<std::uint32_t>(stream, std::uint32_t(text.size()));
            stream.write(text.data(), std::streamsize(text.size()));
        }
        return bool(stream);
    }

    bool write(const Record& r) {
        Detail::write_le<std::uint16_t>(stream, std::uint16_t(r.fen.size()));
        stream.write(r.fen.data(), std::streamsize(r.fen.size()));
        Detail::write_le<std::int16_t>(stream, r.score);
        Detail::write_le<std::int8_t>(stream, r.result);
        Detail::write_le<std::uint8_t>(stream, r.flags);
        Detail::write_le<std::uint16_t>(stream, r.ply);
        Detail::write_le<std::uint8_t>(stream, std::uint8_t(r.move.size()));
        stream.write(r.move.data(), std::streamsize(r.move.size()));
        return bool(stream);
    }

    void flush() { stream.flush(); }
    void close() { stream.close(); }

   private:
    std::ofstream stream;
};

class Reader {
   public:
    Reader() = default;
    explicit Reader(const std::string& filename) { open(filename); }

    bool open(const std::string& filename) {
        gzip.reset();
        file.close();
        file.clear();
        header.clear();
        file.open(filename, std::ios::binary);
        unsigned char first[2] = {};
        file.read(reinterpret_cast<char*>(first), 2);
        file.clear();
        file.seekg(0);
        if (GzipStreamBuf::is_gzip(first))
        {
            gzip = std::make_unique<GzipStreamBuf>(file);
            stream.rdbuf(gzip.get());
        }
        else
            stream.rdbuf(file.rdbuf());
        stream.clear();
        char          magic[8];
        std::uint32_t version, size;
        if (!stream.read(magic, sizeof(magic)) || std::memcmp(magic, Magic, sizeof(Magic))
            || !Detail::read_le(stream, version) || version != FormatVersion
            || !Detail::read_le(stream, size) || size > MaxHeaderSize)
            return valid = false;
        std::string text(size, '\0');
        if (size && !stream.read(&text[0], size))
            return valid = false;
        std::istringstream ss(text);
        for (std::string line; std::getline(ss, line);)
        {
            auto eq = line.find('=');
            if (eq != std::string::npos)
                header[line.substr(0, eq)] = line.substr(eq + 1);
        }
        return valid = true;
    }

    // Reads the next record. Returns false at the end of the file.
    bool read(Record& r) {
        if (!valid)
            return false;
        std::uint16_t len;
        if (!Detail::read_le(stream, len))
            return false;
        r.fen.resize(len);
        std::uint8_t moveLen;
        if ((len && !stream.read(&r.fen[0], len)) || !Detail::read_le(stream, r.score)
            || !Detail::read_le(stream, r.result) || !Detail::read_le(stream, r.flags)
            || !Detail::read_le(stream, r.ply) || !Detail::read_le(stream, moveLen))
            return false;
        r.move.resize(moveLen);
        return !moveLen || bool(stream.read(&r.move[0], moveLen));
    }

    bool          is_valid() const { return valid; }
    const Header& get_header() const { return header; }

   private:
    std::ifstream                  file;
    std::unique_ptr<GzipStreamBuf> gzip;
    std::istream                   stream{nullptr};
    Header                         header;
    bool                           valid = false;
};

}  // namespace Stockfish::Training

#endif  // #ifndef FSF_TRAINING_DATA_H_INCLUDED

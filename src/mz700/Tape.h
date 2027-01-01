// SPDX-License-Identifier: GPL-3.0-or-later
// Sharp MZ-700 cassette tape (MZT/MZF), read-only playback and direct boot.
// Pulse timing follows the MZ-700 monitor: short pulse 240+264 us,
// long pulse 464+494 us, read point 368 us after the rising edge.
#pragma once
#include <cstddef>
#include <cstdint>

namespace mz700 {
class Tape {
public:
    static constexpr unsigned CpuHz = 3546894;
    static constexpr unsigned HeaderSize = 128;
    static constexpr unsigned MaxSize = 80 * 1024;
    static constexpr unsigned GapTicks = CpuHz; // one second between records
    static constexpr unsigned ShortHigh = 851;  // 240 us at 3.546894 MHz
    static constexpr unsigned ShortLow = 936;   // 264 us
    static constexpr unsigned LongHigh = 1646;  // 464 us
    static constexpr unsigned LongLow = 1752;   // 494 us
    static constexpr unsigned ShortLen = ShortHigh + ShortLow;
    static constexpr unsigned LongLen = LongHigh + LongLow;

    static unsigned bodySize(const uint8_t* header) {
        return unsigned(header[0x12]) | (unsigned(header[0x13]) << 8);
    }

    struct Program {
        unsigned size;
        uint16_t load, entry;
        uint8_t attr;
    };
    // Only machine-code files (attribute 01h) can be launched directly.
    static bool directProgram(const uint8_t* header, Program& program) {
        if (!header || header[0] != 0x01) return false;
        const unsigned size = bodySize(header);
        unsigned load = unsigned(header[0x14]) | (unsigned(header[0x15]) << 8);
        const unsigned entry = unsigned(header[0x16]) | (unsigned(header[0x17]) << 8);
        if (load == 0x8000 && entry == 0 && size <= 0x7fe0) load = 0;
        if (!size || size > 65536u - load || entry < load || entry >= load + size)
            return false;
        program = {size, uint16_t(load), uint16_t(entry), header[0]};
        return true;
    }

    const uint8_t* firstHeader() const { return count_ ? (reader_ ? firstHeader_ : image_) : nullptr; }
    bool readFirstBody(uint8_t* dst, unsigned n) {
        if (!count_ || n != bodySize(firstHeader())) return false;
        return readAt(HeaderSize, dst, n);
    }

    using Reader = bool (*)(void*, uint32_t, uint8_t*, unsigned);
    using Resize = bool (*)(void*, uint32_t);
    using Sync = bool (*)(void*);
    // Bounded record index keeps the machine state small on RP2040.
    static constexpr unsigned MaxRecords = 64;
    enum class Mount { Ok, Invalid, IoError };

    // The caller keeps the file open. An empty file is a blank cassette.
    Mount insertFile(void* context, Reader read, uint32_t size) {
        eject();
        if (!read) return Mount::IoError;
        context_ = context;
        reader_ = read;
        imageSize_ = size;
        uint32_t pos = 0;
        unsigned count = 0;
        uint8_t header[HeaderSize];
        while (pos < size) {
            if (count == MaxRecords || size - pos <= HeaderSize) {
                eject();
                return Mount::Invalid;
            }
            if (!readAt(pos, header, sizeof header)) {
                eject();
                return Mount::IoError;
            }
            const unsigned body = bodySize(header);
            if (!body || body > size - pos - HeaderSize) {
                eject();
                return Mount::Invalid;
            }
            if (!count)
                for (unsigned i = 0; i < HeaderSize; ++i) firstHeader_[i] = header[i];
            uint16_t sum = 0;
            for (unsigned done = 0; done < body;) {
                unsigned n = body - done;
                if (n > sizeof cache_) n = sizeof cache_;
                if (!readAt(pos + HeaderSize + done, cache_, n)) {
                    eject();
                    return Mount::IoError;
                }
                sum = uint16_t(sum + checksum(cache_, n));
                done += n;
            }
            records_[count++] = {pos, checksum(header, sizeof header), sum, uint16_t(body)};
            pos += HeaderSize + body;
        }
        count_ = count;
        inserted_ = true;
        rewind();
        return Mount::Ok;
    }

    bool insert(const uint8_t* data, size_t size) {
        eject();
        if (!data || size <= HeaderSize || size > MaxSize) return false;
        unsigned count = 0;
        for (size_t pos = 0; pos < size;) {
            if (size - pos <= HeaderSize) return false;
            const unsigned body = bodySize(data + pos);
            if (!body || body > size - pos - HeaderSize) return false;
            records_[count++] = {uint32_t(pos), checksum(data + pos, HeaderSize),
                checksum(data + pos + HeaderSize, body), uint16_t(body)};
            pos += HeaderSize + body;
        }
        image_ = data;
        imageSize_ = unsigned(size);
        count_ = count;
        inserted_ = true;
        rewind();
        return true;
    }

    void eject() {
        reader_ = nullptr;
        context_ = nullptr;
        inserted_ = false;
        image_ = nullptr;
        imageSize_ = 0;
        count_ = record_ = 0;
        mode_ = Mode::Stop;
        seg_ = End;
        index_ = offset_ = 0;
        high_ = 0;
        duration_ = GapTicks;
        motor_ = false;
        wdata_ = false;
    }

    void rewind() {
        mode_ = Mode::Stop;
        record_ = 0;
        seg_ = count_ ? 0 : End;
        index_ = offset_ = 0;
        if (count_) {
            loadRecord(0);
            cachePulse();
        }
        if (motor_ && inserted_ && !ioFault_ && !atEnd()) mode_ = Mode::Play;
    }

    void setMotor(bool on) {
        if (motor_ == on) return;
        motor_ = on;
        if (!inserted_ || ioFault_) return;
        if (on) {
            if (!atEnd()) mode_ = Mode::Play;
        } else if (mode_ == Mode::Play) {
            mode_ = Mode::Stop;
        }
    }
    void setDataOut(bool high) { wdata_ = high; }
    bool motor() const { return motor_; }
    bool inserted() const { return inserted_; }
    bool ioFault() const { return ioFault_; }
    unsigned recordCount() const { return count_; }
    unsigned positionRecord() const {
        return atEnd() ? count_ : record_ + unsigned(seg_ == DataSegments);
    }

    enum class Seek { Home, End, Previous, Next };
    enum class SeekResult : uint8_t { Ok, NoTape, IoError };
    SeekResult seek(Seek action) {
        if (!inserted_) return SeekResult::NoTape;
        if (ioFault_) return SeekResult::IoError;
        unsigned target = positionRecord();
        switch (action) {
        case Seek::Home: target = 0; break;
        case Seek::End: target = count_; break;
        case Seek::Previous: if (target) --target; break;
        case Seek::Next: if (target < count_) ++target; break;
        }
        mode_ = Mode::Stop;
        index_ = offset_ = 0;
        if (target == count_) {
            if (count_) loadRecord(count_ - 1);
            seg_ = End;
            high_ = 0;
            duration_ = GapTicks;
        } else {
            loadRecord(target);
            seg_ = 0;
            cachePulse();
        }
        return SeekResult::Ok;
    }

    // MZT name is a 17-byte field; CR terminates it.
    bool recordName(unsigned record, char (&name)[18]) const {
        name[0] = '\0';
        if (record >= count_) return false;
        uint8_t h[HeaderSize];
        if (!readAt(records_[record].offset, h, HeaderSize)) return false;
        for (unsigned i = 0; i < 17; ++i) {
            const uint8_t c = h[1 + i];
            if (c == 0x0d || c == 0) break;
            name[i] = (c >= 0x20 && c < 0x7f) ? char(c) : '?';
            name[i + 1] = '\0';
        }
        return true;
    }

    void consumeFirstRecord() {
        rewind();
        if (!count_) return;
        seg_ = count_ > 1 ? DataSegments : End;
        if (!atEnd()) cachePulse();
    }

    // 8255 port C bits used by the MZ-700 cassette interface:
    // PC1 = WDATA, PC3 = motor on, PC5 = RDATA (read by Machine).
    void setPC(uint8_t value) {
        wdata_ = (value & 0x02) != 0;
        setMotor((value & 0x08) != 0);
    }

    bool readData() const {
        return inserted_ && !ioFault_ && mode_ == Mode::Play &&
            !atEnd() && offset_ < high_;
    }
    bool monitorData() const { return readData(); }

    // Advance cassette movement by CPU T-states.
    void advance(unsigned ticks) {
        if (ticks && mode_ == Mode::Play) advancePlay(ticks);
    }

private:
    enum class Mode : uint8_t { Stop, Play };
    struct Segment {
        uint32_t data; // byte offset in image; UINT32_MAX for fixed pulses
        uint32_t pulses;
        unsigned bytes;
        uint16_t sum;
        bool bit;
    };
    static constexpr unsigned DataSegments = 14, End = 15;
    struct Record { uint32_t offset; uint16_t headerSum, bodySum, body; };

    Record records_[MaxRecords]{};
    void* context_ = nullptr;
    Reader reader_ = nullptr;
    bool ioFault_ = false;
    uint8_t cache_[512]{}, firstHeader_[HeaderSize]{};
    uint32_t cachePos_ = 0;
    unsigned cacheLen_ = 0;
    const uint8_t* image_ = nullptr;
    unsigned count_ = 0, record_ = 0;
    unsigned imageSize_ = 0;
    bool inserted_ = false, motor_ = false, wdata_ = false;
    Mode mode_ = Mode::Stop;
    Segment segments_[End]{};
    unsigned seg_ = End, index_ = 0, offset_ = 0;
    unsigned high_ = 0, duration_ = ShortLen;

    bool readAt(uint32_t pos, uint8_t* dst, unsigned n) const {
        if (pos > imageSize_ || n > imageSize_ - pos) return false;
        if (reader_) return reader_(context_, pos, dst, n);
        for (unsigned i = 0; i < n; ++i) dst[i] = image_[pos + i];
        return true;
    }
    bool byteAt(uint32_t pos, uint8_t& v) {
        if (!reader_) {
            v = image_[pos];
            return true;
        }
        if (!cacheLen_ || pos < cachePos_ || pos - cachePos_ >= cacheLen_) {
            cachePos_ = pos & ~uint32_t(511);
            cacheLen_ = imageSize_ - cachePos_;
            if (cacheLen_ > sizeof cache_) cacheLen_ = sizeof cache_;
            if (!readAt(cachePos_, cache_, cacheLen_)) {
                cacheLen_ = 0;
                ioFault_ = true;
                mode_ = Mode::Stop;
                return false;
            }
        }
        v = cache_[pos - cachePos_];
        return true;
    }
    static uint16_t checksum(const uint8_t* p, unsigned n) {
        unsigned sum = 0;
        for (unsigned i = 0; i < n; ++i)
            for (unsigned b = 0; b < 8; ++b) sum += (p[i] >> b) & 1;
        return uint16_t(sum);
    }
    static void addFileBlock(Segment* segments, unsigned& n, uint32_t p, unsigned bytes,
                             unsigned leader, unsigned mark, uint16_t sum) {
        const Segment block{p, (bytes + 2) * 9 + 1, bytes, sum, false};
        segments[n++] = {UINT32_MAX, leader, 0, 0, false};
        segments[n++] = {UINT32_MAX, mark, 0, 0, true};
        segments[n++] = {UINT32_MAX, mark, 0, 0, false};
        segments[n++] = {UINT32_MAX, 1, 0, 0, true};
        segments[n++] = block;
        segments[n++] = {UINT32_MAX, 256, 0, 0, false};
        segments[n++] = block;
    }
    static void buildSegments(const Record& r, Segment* segments) {
        const uint32_t p = r.offset;
        unsigned n = 0;
        addFileBlock(segments, n, p, HeaderSize, 22000, 40, r.headerSum);
        addFileBlock(segments, n, p + HeaderSize, r.body, 11000, 20, r.bodySum);
        segments[DataSegments] = {UINT32_MAX, 1, 0, 0, false};
    }
    void loadRecord(unsigned record) {
        record_ = record;
        buildSegments(records_[record], segments_);
    }
    void cachePulse() {
        if (seg_ == DataSegments) {
            high_ = 0;
            duration_ = GapTicks;
            return;
        }
        const auto& s = segments_[seg_];
        bool bit = s.bit;
        if (s.data != UINT32_MAX) {
            const unsigned byte = index_ / 9, b = index_ % 9;
            if (!b) {
                bit = true; // start pulse, including final long
            } else {
                uint8_t v;
                if (byte < s.bytes) {
                    if (!byteAt(s.data + byte, v)) return;
                } else {
                    v = uint8_t(byte == s.bytes ? s.sum >> 8 : s.sum);
                }
                bit = ((v >> (8 - b)) & 1) != 0;
            }
        }
        high_ = bit ? LongHigh : ShortHigh;
        duration_ = bit ? LongLen : ShortLen;
    }
    bool atStart() const { return !record_ && !seg_ && !index_ && !offset_; }
    bool atEnd() const { return seg_ == End; }
    unsigned segmentCount() const { return record_ + 1 < count_ ? End : DataSegments; }
    void advancePlay(unsigned ticks) {
        if (!inserted_ || ioFault_) return;
        if (atEnd()) {
            mode_ = Mode::Stop;
            return;
        }
        offset_ += ticks;
        while (offset_ >= duration_) {
            offset_ -= duration_;
            if (++index_ == segments_[seg_].pulses) {
                ++seg_;
                index_ = 0;
                if (seg_ >= segmentCount()) {
                    if (record_ + 1 < count_) {
                        loadRecord(record_ + 1);
                        seg_ = 0;
                    } else {
                        seg_ = End;
                    }
                }
            }
            if (seg_ == End) {
                offset_ = 0;
                mode_ = Mode::Stop;
                high_ = 0;
                duration_ = GapTicks;
                return;
            }
            cachePulse();
            if (ioFault_) return;
        }
    }
};
}

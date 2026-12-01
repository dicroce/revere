#ifndef _r_tapo_r_tapo_ts_h
#define _r_tapo_r_tapo_ts_h

#include "r_utils/r_macro.h"
#include <cstddef>
#include <cstdint>
#include <vector>

// The MPEG transport stream (ISO/IEC 13818-1) a Tapo camera takes the talk's audio in: one program with one audio
// track, G.711 A-law at 8 kHz under Tapo's own stream type (0x90, as go2rtc documents it), one PES per audio packet.

namespace r_tapo
{

// CRC-32/MPEG-2, over a PSI section (the table's own CRC included, a section that's whole gives 0).
R_API uint32_t mpeg_crc32(const uint8_t* data, size_t size);

class r_tapo_ts_muxer final
{
public:
    static const size_t TS_PACKET_SIZE = 188;
    static const uint16_t PMT_PID = 0x1000;
    static const uint16_t AUDIO_PID = 0x0100;
    static const uint8_t STREAM_TYPE_PCMA_TAPO = 0x90;

    // The program's tables (PAT then PMT), sent before the first audio and whenever a reader should find them again.
    R_API std::vector<uint8_t> tables();

    // One packet of A-law audio as a PES at its time (pts in 90 kHz), in as many TS packets as it takes.
    R_API std::vector<uint8_t> audio(const uint8_t* alaw, size_t size, uint64_t pts_90k);

private:
    void _packetize(std::vector<uint8_t>& out, uint16_t pid, const uint8_t* data, size_t size, uint8_t& cc);
    uint8_t _pat_cc {0};
    uint8_t _pmt_cc {0};
    uint8_t _audio_cc {0};
};

}

#endif

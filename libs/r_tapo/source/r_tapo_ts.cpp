#include "r_tapo/r_tapo_ts.h"
#include <algorithm>
#include <cstring>

using namespace std;
using namespace r_tapo;

uint32_t r_tapo::mpeg_crc32(const uint8_t* data, size_t size)
{
    uint32_t crc = 0xFFFFFFFF;
    for(size_t i = 0; i < size; ++i)
    {
        crc ^= (uint32_t)data[i] << 24;
        for(int b = 0; b < 8; ++b)
            crc = (crc & 0x80000000) ? (crc << 1) ^ 0x04C11DB7 : (crc << 1);
    }
    return crc;
}

namespace
{

// A PSI section (pointer field, then the table) with its CRC.
vector<uint8_t> section(vector<uint8_t> table)
{
    auto crc = mpeg_crc32(table.data(), table.size());
    table.push_back((uint8_t)(crc >> 24));
    table.push_back((uint8_t)(crc >> 16));
    table.push_back((uint8_t)(crc >> 8));
    table.push_back((uint8_t)crc);
    table.insert(table.begin(), 0x00);  // pointer field
    return table;
}

}

void r_tapo_ts_muxer::_packetize(vector<uint8_t>& out, uint16_t pid, const uint8_t* data, size_t size, uint8_t& cc)
{
    size_t done = 0;
    bool first = true;
    while(first || done < size)
    {
        uint8_t pkt[TS_PACKET_SIZE];
        size_t left = size - done;
        size_t room = TS_PACKET_SIZE - 4;
        pkt[0] = 0x47;
        pkt[1] = (uint8_t)((first ? 0x40 : 0x00) | ((pid >> 8) & 0x1F));
        pkt[2] = (uint8_t)(pid & 0xFF);
        size_t at = 4;
        if(left < room)
        {
            // The last packet: an adaptation field of stuffing fills it to 188.
            size_t af = room - left;              // the adaptation field's bytes, its length byte included
            pkt[3] = (uint8_t)(0x30 | (cc & 0x0F));
            pkt[4] = (uint8_t)(af - 1);
            if(af > 1)
            {
                pkt[5] = 0x00;                    // no flags
                memset(pkt + 6, 0xFF, af - 2);
            }
            at = 4 + af;
        }
        else pkt[3] = (uint8_t)(0x10 | (cc & 0x0F));
        size_t n = TS_PACKET_SIZE - at;
        if(n > 0)
            memcpy(pkt + at, data + done, n);
        done += n;
        cc = (uint8_t)((cc + 1) & 0x0F);
        out.insert(out.end(), pkt, pkt + TS_PACKET_SIZE);
        first = false;
    }
}

vector<uint8_t> r_tapo_ts_muxer::tables()
{
    vector<uint8_t> out;
    // PAT: program 1 at PMT_PID.
    auto pat = section({0x00, 0xB0, 0x0D, 0x00, 0x01, 0xC1, 0x00, 0x00,
                        0x00, 0x01, (uint8_t)(0xE0 | (PMT_PID >> 8)), (uint8_t)(PMT_PID & 0xFF)});
    _packetize(out, 0x0000, pat.data(), pat.size(), _pat_cc);
    // PMT: program 1, its clock on the audio, one stream (Tapo's A-law) at AUDIO_PID.
    auto pmt = section({0x02, 0xB0, 0x12, 0x00, 0x01, 0xC1, 0x00, 0x00,
                        (uint8_t)(0xE0 | (AUDIO_PID >> 8)), (uint8_t)(AUDIO_PID & 0xFF), 0xF0, 0x00,
                        STREAM_TYPE_PCMA_TAPO, (uint8_t)(0xE0 | (AUDIO_PID >> 8)), (uint8_t)(AUDIO_PID & 0xFF), 0xF0, 0x00});
    _packetize(out, PMT_PID, pmt.data(), pmt.size(), _pmt_cc);
    return out;
}

vector<uint8_t> r_tapo_ts_muxer::audio(const uint8_t* alaw, size_t size, uint64_t pts_90k)
{
    // PES: an audio stream (0xC0) with a PTS.
    vector<uint8_t> pes;
    size_t len = 3 + 5 + size;            // header flags, header length, PTS, then the audio
    pes.reserve(9 + 5 + size);
    pes.insert(pes.end(), {0x00, 0x00, 0x01, 0xC0, (uint8_t)((len >> 8) & 0xFF), (uint8_t)(len & 0xFF), 0x80, 0x80, 0x05});
    uint64_t p = pts_90k & 0x1FFFFFFFFULL;
    pes.push_back((uint8_t)(0x21 | ((p >> 29) & 0x0E)));
    pes.push_back((uint8_t)(p >> 22));
    pes.push_back((uint8_t)(0x01 | ((p >> 14) & 0xFE)));
    pes.push_back((uint8_t)(p >> 7));
    pes.push_back((uint8_t)(0x01 | ((p << 1) & 0xFE)));
    if(size > 0)
        pes.insert(pes.end(), alaw, alaw + size);
    vector<uint8_t> out;
    _packetize(out, AUDIO_PID, pes.data(), pes.size(), _audio_cc);
    return out;
}

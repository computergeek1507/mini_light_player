#ifndef MP4TRACK_H
#define MP4TRACK_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Finds the sound track of an mp4, m4a or mov file: where its packets are and
// how to set the decoder up. Any picture is passed over without being read.
class Mp4Track
{
public:
    // Reads exactly size bytes at an offset, or returns false.
    using Reader = std::function<bool(uint64_t offset, void* data, size_t size)>;

    struct Packet
    {
        uint64_t Offset;
        uint32_t Size;
    };

    // Returns why it cannot be played, empty if it can.
    std::string Open(Reader const& read);

    std::vector<uint8_t> Config; // AudioSpecificConfig of the AAC decoder
    std::vector<Packet> Packets;

    // From the edit list, in seconds: how long the sound starts after the
    // beginning, and how much of it encoders put in front that is to be cut.
    double Delay{ 0 };
    double Skip{ 0 };
    // Of the sound including the delay, 0 when not known.
    double Duration{ 0 };
};

#endif

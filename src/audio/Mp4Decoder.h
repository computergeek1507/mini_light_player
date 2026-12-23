#ifndef MP4DECODER_H
#define MP4DECODER_H

#include "../miniaudio.h"

#include <string>

// Lets miniaudio play the AAC sound track of mp4 files.
namespace Mp4Decoder
{
    [[nodiscard]] ma_decoding_backend_vtable* Backend();

    // Whether a file goes by one of the names such files have.
    [[nodiscard]] bool Handles(std::string const& file);
}

#endif

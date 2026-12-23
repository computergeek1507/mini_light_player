#include "Mp4Decoder.h"

#include "Mp4Track.h"

#include "neaacdec.h"
#include "spdlog/spdlog.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
	// After a jump, a packet needs the ones before it to sound right.
	constexpr size_t kPreroll = 3;

	class Decoder
	{
	public:
		ma_data_source_base Source{}; // first, miniaudio casts to it

		Decoder(ma_read_proc read, ma_seek_proc seek, void* user) : m_read(read), m_seek(seek), m_user(user) {}
		~Decoder()
		{
			if (m_aac != nullptr)
			{
				NeAACDecClose(m_aac);
			}
		}
		Decoder(Decoder const&) = delete;
		Decoder& operator=(Decoder const&) = delete;

		std::string Open()
		{
			std::string const problem = m_track.Open([this](uint64_t offset, void* data, size_t size) { return ReadAt(offset, data, size); });
			if (!problem.empty())
			{
				return problem;
			}

			m_aac = NeAACDecOpen();
			if (m_aac == nullptr)
			{
				return "the decoder did not start";
			}
			auto* const config = NeAACDecGetCurrentConfiguration(m_aac);
			config->outputFormat = FAAD_FMT_FLOAT;
			config->downMatrix = 1; // surround sound to stereo
			unsigned long rate{ 0 };
			unsigned char channels{ 0 };
			if (NeAACDecSetConfiguration(m_aac, config) == 0 ||
				NeAACDecInit2(m_aac, m_track.Config.data(), static_cast<unsigned long>(m_track.Config.size()), &rate, &channels) < 0)
			{
				return "this kind of AAC is not supported";
			}

			// Only a decoded packet tells for sure what comes out.
			for (m_next = 0; m_next < std::min<size_t>(m_track.Packets.size(), 20) && m_packetFrames == 0; ++m_next)
			{
				NeAACDecFrameInfo info{};
				if (Decode(m_next, info) != nullptr && info.samples > 0 && info.channels > 0)
				{
					Rate = static_cast<ma_uint32>(info.samplerate);
					Channels = info.channels;
					m_packetFrames = info.samples / info.channels;
				}
			}
			if (m_packetFrames == 0 || Rate == 0 || Channels > 2)
			{
				return "its sound could not be decoded";
			}
			m_delay = std::llround(m_track.Delay * Rate);
			m_skip = std::llround(m_track.Skip * Rate);
			auto const decoded = static_cast<int64_t>(m_track.Packets.size() * m_packetFrames);
			Length = static_cast<ma_uint64>(std::max<int64_t>(0, m_delay + decoded - m_skip));
			if (m_track.Duration > 0)
			{
				Length = std::min<ma_uint64>(Length, static_cast<ma_uint64>(std::llround(m_track.Duration * Rate)));
			}
			Seek(0);
			return {};
		}

		ma_uint64 Read(float* out, ma_uint64 count)
		{
			ma_uint64 done{ 0 };
			count = std::min(count, Length - std::min(Length, Cursor));
			while (done < count)
			{
				ma_uint64 const wanted = count - done;
				ma_uint64 now{ 0 };
				if (Cursor < static_cast<ma_uint64>(m_delay))
				{
					now = std::min<ma_uint64>(wanted, static_cast<ma_uint64>(m_delay) - Cursor);
					Copy(out, nullptr, done, now);
				}
				else
				{
					if (m_bufferAt >= m_packetFrames && !Fill())
					{
						break;
					}
					now = std::min<ma_uint64>(wanted, m_packetFrames - m_bufferAt);
					Copy(out, m_buffer.data() + m_bufferAt * Channels, done, now);
					m_bufferAt += static_cast<size_t>(now);
				}
				done += now;
				Cursor += now;
			}
			return done;
		}

		void Seek(ma_uint64 frame)
		{
			Cursor = std::min(frame, Length);
			uint64_t const at = static_cast<uint64_t>(std::max<int64_t>(0, static_cast<int64_t>(Cursor) - m_delay) + m_skip);
			size_t const target = static_cast<size_t>(at / m_packetFrames);
			m_next = target > kPreroll ? target - kPreroll : 0;
			NeAACDecPostSeekReset(m_aac, 0);
			while (m_next <= target && Fill())
			{
			}
			m_bufferAt = static_cast<size_t>(at % m_packetFrames);
		}

		ma_uint32 Rate{ 0 };
		ma_uint32 Channels{ 0 };
		ma_uint64 Length{ 0 };
		ma_uint64 Cursor{ 0 };

	private:
		bool ReadAt(uint64_t offset, void* data, size_t size)
		{
			size_t got{ 0 };
			return offset <= static_cast<uint64_t>(INT64_MAX) &&
				m_seek(m_user, static_cast<ma_int64>(offset), ma_seek_origin_start) == MA_SUCCESS &&
				m_read(m_user, data, size, &got) == MA_SUCCESS && got == size;
		}

		void Copy(float* out, float const* from, ma_uint64 at, ma_uint64 frames) const
		{
			if (out == nullptr)
			{
				return;
			}
			size_t const values = static_cast<size_t>(frames) * Channels;
			out += at * Channels;
			if (from == nullptr)
			{
				std::fill_n(out, values, 0.0f);
			}
			else
			{
				std::copy_n(from, values, out);
			}
		}

		float const* Decode(size_t number, NeAACDecFrameInfo& info)
		{
			auto const& packet = m_track.Packets[number];
			if (packet.Size == 0 || packet.Size > 1u << 16)
			{
				return nullptr;
			}
			m_packet.assign(packet.Size, 0);
			if (!ReadAt(packet.Offset, m_packet.data(), packet.Size))
			{
				return nullptr;
			}
			auto const* const samples = static_cast<float const*>(NeAACDecDecode(m_aac, &info, m_packet.data(), packet.Size));
			return info.error != 0 ? nullptr : samples;
		}

		// Decodes the next packet. One that gives nothing, as the first does and
		// damaged ones do, counts as silence, so the lights stay with the music.
		bool Fill()
		{
			if (m_next >= m_track.Packets.size())
			{
				return false;
			}
			m_buffer.assign(m_packetFrames * Channels, 0.0f);
			m_bufferAt = 0;
			NeAACDecFrameInfo info{};
			float const* const samples = Decode(m_next++, info);
			if (samples != nullptr && info.channels == Channels)
			{
				std::copy_n(samples, std::min<size_t>(info.samples, m_buffer.size()), m_buffer.begin());
			}
			return true;
		}

		ma_read_proc m_read;
		ma_seek_proc m_seek;
		void* m_user;
		Mp4Track m_track;
		NeAACDecHandle m_aac{ nullptr };
		int64_t m_delay{ 0 };
		int64_t m_skip{ 0 };
		size_t m_packetFrames{ 0 };
		size_t m_next{ 0 };
		size_t m_bufferAt{ 0 };
		std::vector<float> m_buffer;
		std::vector<uint8_t> m_packet;
	};

	Decoder& Of(ma_data_source* source)
	{
		return *static_cast<Decoder*>(source);
	}

	ma_data_source_vtable g_source{
		[](ma_data_source* source, void* out, ma_uint64 count, ma_uint64* read)
		{
			ma_uint64 const done = Of(source).Read(static_cast<float*>(out), count);
			if (read != nullptr)
			{
				*read = done;
			}
			return done == 0 && count > 0 ? MA_AT_END : MA_SUCCESS;
		},
		[](ma_data_source* source, ma_uint64 frame)
		{
			Of(source).Seek(frame);
			return MA_SUCCESS;
		},
		[](ma_data_source* source, ma_format* format, ma_uint32* channels, ma_uint32* rate, ma_channel* map, size_t mapSize)
		{
			if (format != nullptr) *format = ma_format_f32;
			if (channels != nullptr) *channels = Of(source).Channels;
			if (rate != nullptr) *rate = Of(source).Rate;
			if (map != nullptr) ma_channel_map_init_standard(ma_standard_channel_map_default, map, mapSize, Of(source).Channels);
			return MA_SUCCESS;
		},
		[](ma_data_source* source, ma_uint64* cursor)
		{
			*cursor = Of(source).Cursor;
			return MA_SUCCESS;
		},
		[](ma_data_source* source, ma_uint64* length)
		{
			*length = Of(source).Length;
			return MA_SUCCESS;
		},
		nullptr,
		0
	};

	ma_result Init(void*, ma_read_proc read, ma_seek_proc seek, ma_tell_proc, void* user,
		ma_decoding_backend_config const*, ma_allocation_callbacks const*, ma_data_source** backend)
	{
		try
		{
			auto decoder = std::make_unique<Decoder>(read, seek, user);
			if (std::string const problem = decoder->Open(); !problem.empty())
			{
				if (auto const logger = spdlog::get("miniplayer")) logger->error("No sound from this file: {}", problem);
				return MA_NO_BACKEND;
			}
			ma_data_source_config config = ma_data_source_config_init();
			config.vtable = &g_source;
			if (ma_data_source_init(&config, &decoder->Source) != MA_SUCCESS)
			{
				return MA_ERROR;
			}
			*backend = decoder.release();
			return MA_SUCCESS;
		}
		catch (std::exception const&) // out of memory; must not reach C code
		{
			return MA_OUT_OF_MEMORY;
		}
	}

	void Uninit(void*, ma_data_source* backend, ma_allocation_callbacks const*)
	{
		auto* const decoder = &Of(backend);
		ma_data_source_uninit(&decoder->Source);
		delete decoder;
	}

	ma_decoding_backend_vtable g_backend{ Init, nullptr, nullptr, nullptr, Uninit };
}

ma_decoding_backend_vtable* Mp4Decoder::Backend()
{
	return &g_backend;
}

bool Mp4Decoder::Handles(std::string const& file)
{
	auto const dot = file.find_last_of('.');
	std::string extension = dot == std::string::npos ? std::string() : file.substr(dot);
	std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return extension == ".mp4" || extension == ".m4a" || extension == ".m4v" || extension == ".mov";
}

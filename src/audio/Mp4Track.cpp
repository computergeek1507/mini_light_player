#include "Mp4Track.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace
{
	// The index of a ten hour video is a few MB. A damaged one must not
	// make the player ask for all the memory there is.
	constexpr uint64_t kMaxIndex = 256ull << 20;

	constexpr uint32_t Code(char const (&name)[5])
	{
		return static_cast<uint32_t>(static_cast<uint8_t>(name[0])) << 24 | static_cast<uint32_t>(static_cast<uint8_t>(name[1])) << 16 |
			static_cast<uint32_t>(static_cast<uint8_t>(name[2])) << 8 | static_cast<uint8_t>(name[3]);
	}

	// A piece of the index. Reading past its end throws.
	class Box
	{
	public:
		Box() = default;
		Box(uint8_t const* data, size_t size) : m_data(data), m_size(size) {}

		[[nodiscard]] size_t Left() const { return m_size; }
		explicit operator bool() const { return m_data != nullptr; }

		uint64_t Number(int bytes)
		{
			uint64_t value{ 0 };
			for (uint8_t const byte : Take(static_cast<size_t>(bytes)))
			{
				value = value << 8 | byte;
			}
			return value;
		}
		uint32_t U32() { return static_cast<uint32_t>(Number(4)); }
		void Pass(size_t bytes) { Take(bytes); }

		std::vector<uint8_t> Take(size_t bytes)
		{
			if (bytes > m_size)
			{
				throw std::runtime_error("the file is damaged");
			}
			std::vector<uint8_t> const taken(m_data, m_data + bytes);
			m_data += bytes;
			m_size -= bytes;
			return taken;
		}

		// The number of entries that follow, checked against what is there.
		size_t Count(size_t entrySize)
		{
			uint32_t const count = U32();
			if (count > m_size / entrySize)
			{
				throw std::runtime_error("the file is damaged");
			}
			return count;
		}

		bool Next(uint32_t& code, Box& content)
		{
			if (m_size < 8)
			{
				return false;
			}
			uint64_t size = U32();
			code = U32();
			if (size == 1)
			{
				size = Number(8);
				size = size < 16 ? 0 : size - 16;
			}
			else
			{
				size = size == 0 ? m_size : size < 8 ? 0 : size - 8;
			}
			size_t const length = static_cast<size_t>(std::min<uint64_t>(size, m_size));
			content = Box(m_data, length);
			m_data += length;
			m_size -= length;
			return true;
		}

		[[nodiscard]] Box Find(uint32_t wanted) const
		{
			Box rest = *this, content;
			uint32_t code{ 0 };
			while (rest.Next(code, content))
			{
				if (code == wanted)
				{
					return content;
				}
			}
			return {};
		}

	private:
		uint8_t const* m_data{ nullptr };
		size_t m_size{ 0 };
	};

	// The time scale and length, stored alike in mvhd and mdhd.
	void ReadTimes(Box box, uint32_t& scale, uint64_t& duration)
	{
		bool const wide = box.Number(1) == 1;
		box.Pass(3 + (wide ? 16 : 8));
		scale = box.U32();
		duration = box.Number(wide ? 8 : 4);
	}

	std::vector<uint8_t> ReadConfig(Box entry)
	{
		// Skips the fields of a sound sample entry; QuickTime has longer ones.
		entry.Pass(8);
		auto const version = entry.Number(2);
		entry.Pass(18 + (version == 1 ? 16 : version == 2 ? 36 : 0));

		Box esds = entry.Find(Code("esds"));
		if (!esds)
		{
			if (Box const wave = entry.Find(Code("wave")))
			{
				esds = wave.Find(Code("esds"));
			}
		}
		if (!esds)
		{
			return {};
		}
		esds.Pass(4);

		// Nested descriptors: 3 holds 4, which holds 5, the one wanted.
		while (esds.Left() >= 2)
		{
			auto const tag = esds.Number(1);
			uint32_t length{ 0 };
			for (int i = 0; i < 4; ++i)
			{
				auto const byte = static_cast<uint32_t>(esds.Number(1));
				length = length << 7 | (byte & 0x7f);
				if ((byte & 0x80) == 0)
				{
					break;
				}
			}
			if (tag == 3)
			{
				esds.Pass(2);
				auto const flags = esds.Number(1);
				if (flags & 0x80) esds.Pass(2);
				if (flags & 0x40) esds.Pass(static_cast<size_t>(esds.Number(1)));
				if (flags & 0x20) esds.Pass(2);
			}
			else if (tag == 4)
			{
				auto const kind = esds.Number(1);
				if (kind != 0x40 && (kind < 0x66 || kind > 0x68))
				{
					return {}; // mp3 and others can hide in here as well
				}
				esds.Pass(12);
			}
			else if (tag == 5)
			{
				return esds.Take(length);
			}
			else
			{
				esds.Pass(length);
			}
		}
		return {};
	}

	std::vector<Mp4Track::Packet> ReadPackets(Box const& table)
	{
		Box sizes = table.Find(Code("stsz")), chunks = table.Find(Code("stsc")), offsets = table.Find(Code("stco"));
		bool const wide = !offsets;
		if (wide)
		{
			offsets = table.Find(Code("co64"));
		}
		if (!sizes || !chunks || !offsets)
		{
			return {};
		}

		sizes.Pass(4);
		uint32_t const fixedSize = sizes.U32();
		size_t const total = fixedSize != 0 ? sizes.U32() : sizes.Count(4);
		offsets.Pass(4);
		size_t const chunkCount = offsets.Count(wide ? 8 : 4);
		chunks.Pass(4);
		size_t runs = chunks.Count(12);

		std::vector<Mp4Track::Packet> packets;
		uint32_t perChunk{ 0 }, nextPerChunk{ 0 };
		uint32_t nextFirst{ std::numeric_limits<uint32_t>::max() };
		auto const nextRun = [&]
			{
				nextFirst = std::numeric_limits<uint32_t>::max();
				if (runs > 0)
				{
					--runs;
					nextFirst = chunks.U32();
					nextPerChunk = chunks.U32();
					chunks.Pass(4);
				}
			};
		nextRun();
		for (size_t chunk = 1; chunk <= chunkCount && packets.size() < total; ++chunk)
		{
			while (chunk >= nextFirst)
			{
				perChunk = nextPerChunk;
				nextRun();
			}
			uint64_t offset = offsets.Number(wide ? 8 : 4);
			for (uint32_t i = 0; i < perChunk && packets.size() < total; ++i)
			{
				uint32_t const size = fixedSize != 0 ? fixedSize : sizes.U32();
				packets.push_back({ offset, size });
				offset += size;
				if (packets.size() > kMaxIndex / sizeof(Mp4Track::Packet))
				{
					throw std::runtime_error("the file is damaged");
				}
			}
		}
		return packets;
	}
}

std::string Mp4Track::Open(Reader const& read)
{
	std::vector<uint8_t> index;
	uint64_t offset{ 0 };
	while (index.empty())
	{
		uint8_t head[16];
		if (!read(offset, head, 8))
		{
			return offset == 0 ? "it is not an mp4 file" : "it has no index, so it is not complete";
		}
		Box header(head, 16);
		uint64_t size = header.U32();
		uint32_t const code = header.U32();
		if (offset == 0 && code != Code("ftyp") && code != Code("moov") && code != Code("wide") && code != Code("mdat") && code != Code("free"))
		{
			return "it is not an mp4 file";
		}
		uint64_t used = 8;
		if (size == 1)
		{
			if (!read(offset + 8, head + 8, 8))
			{
				return "the file is damaged";
			}
			size = header.Number(8);
			used = 16;
		}
		if (size < used || size > std::numeric_limits<int64_t>::max() - offset)
		{
			return "it has no index, so it is not complete";
		}
		if (code == Code("moov"))
		{
			if (size - used > kMaxIndex || size == used)
			{
				return "the file is damaged";
			}
			index.resize(static_cast<size_t>(size - used));
			if (!read(offset + used, index.data(), index.size()))
			{
				return "the file is damaged";
			}
		}
		offset += size;
	}

	try
	{
		Box const movie(index.data(), index.size());
		uint32_t movieScale{ 0 };
		uint64_t movieDuration{ 0 };
		if (Box const header = movie.Find(Code("mvhd")))
		{
			ReadTimes(header, movieScale, movieDuration);
		}

		bool sound{ false };
		Box rest = movie, track;
		uint32_t code{ 0 };
		while (rest.Next(code, track))
		{
			Box const media = code == Code("trak") ? track.Find(Code("mdia")) : Box();
			Box handler = media ? media.Find(Code("hdlr")) : Box();
			Box const times = media ? media.Find(Code("mdhd")) : Box();
			Box const info = media ? media.Find(Code("minf")) : Box();
			Box const table = info ? info.Find(Code("stbl")) : Box();
			Box formats = table ? table.Find(Code("stsd")) : Box();
			if (!handler || !times || !formats)
			{
				continue;
			}
			handler.Pass(8);
			if (handler.U32() != Code("soun"))
			{
				continue;
			}
			sound = true;

			formats.Pass(8);
			Box const entry = formats.Find(Code("mp4a"));
			Config = entry ? ReadConfig(entry) : std::vector<uint8_t>();
			if (Config.empty())
			{
				continue; // there may be another track in a common format
			}
			Packets = ReadPackets(table);
			if (Packets.empty())
			{
				return movie.Find(Code("mvex")) ? "it is a fragmented mp4, which is meant for streaming" : "its sound track is empty";
			}

			uint32_t scale{ 0 };
			uint64_t duration{ 0 };
			ReadTimes(times, scale, duration);
			Duration = scale != 0 ? static_cast<double>(duration) / scale : 0;

			Box const edits = track.Find(Code("edts"));
			Box list = edits ? edits.Find(Code("elst")) : Box();
			if (list && scale != 0 && movieScale != 0)
			{
				int const bytes = list.Number(1) == 1 ? 8 : 4;
				list.Pass(3);
				for (size_t left = list.Count(static_cast<size_t>(bytes) * 2 + 4); left > 0; --left)
				{
					double const length = static_cast<double>(list.Number(bytes)) / movieScale;
					uint64_t const from = list.Number(bytes);
					list.Pass(4);
					if (from == (bytes == 8 ? std::numeric_limits<uint64_t>::max() : std::numeric_limits<uint32_t>::max()))
					{
						Delay += length;
						continue;
					}
					// Cutting further in is not something encoders do.
					Skip = std::min(static_cast<double>(from) / scale, Duration);
					Duration = length > 0 ? std::min(length, Duration - Skip) : Duration - Skip;
					break;
				}
			}
			if (Delay > 24 * 3600)
			{
				return "the file is damaged";
			}
			Duration = Duration > 0 ? Duration + Delay : 0;
			return {};
		}
		return sound ? "its sound is not AAC" : "it has no sound";
	}
	catch (std::runtime_error const& ex)
	{
		return ex.what();
	}
}

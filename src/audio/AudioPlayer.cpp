#include "AudioPlayer.h"

// miniaudio is header only; this is the single translation unit that compiles it.
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "../miniaudio.h"

#include "Mp4Decoder.h"

#include "spdlog/spdlog.h"

struct AudioPlayer::Impl
{
	ma_context context{};
	bool contextReady{ false };
	ma_engine engine{};
	ma_sound sound{};
	bool engineReady{ false };
	bool soundReady{ false };

	// For mp4 files, which the engine cannot load by itself.
	ma_resource_manager mp4{};
	bool mp4Ready{ false };
	ma_resource_manager_data_source stream{};
	bool streamReady{ false };
};

AudioPlayer::AudioPlayer() : m_impl(std::make_unique<Impl>())
{
	m_impl->contextReady = ma_context_init(nullptr, 0, nullptr, &m_impl->context) == MA_SUCCESS;

	// The device itself is opened by the first Load(), by which time the
	// configured one is known.
	m_reopen = true;
}

bool AudioPlayer::OpenEngine()
{
	auto logger = spdlog::get("miniplayer");
	CloseEngine();
	m_reopen = false;

	ma_engine_config config = ma_engine_config_init();
	ma_device_id chosen{};
	if (m_impl->contextReady)
	{
		config.pContext = &m_impl->context;

		if (!m_deviceName.empty())
		{
			ma_device_info* devices{ nullptr };
			ma_uint32 count{ 0 };
			if (ma_context_get_devices(&m_impl->context, &devices, &count, nullptr, nullptr) == MA_SUCCESS)
			{
				for (ma_uint32 i = 0; i < count; ++i)
				{
					if (m_deviceName == devices[i].name)
					{
						chosen = devices[i].id;
						config.pPlaybackDeviceID = &chosen;
					}
				}
			}
			if (config.pPlaybackDeviceID == nullptr)
			{
				if (logger) logger->warn("Audio device '{}' not found, using the default", m_deviceName);
				m_reopen = true; // look for it again next time
			}
		}
	}

	if (ma_engine_init(&config, &m_impl->engine) != MA_SUCCESS)
	{
		if (logger) logger->error("Unable to initialise the audio engine");
		m_reopen = true;
		return false;
	}
	m_impl->engineReady = true;
	SetVolume(m_volume);
	return true;
}

void AudioPlayer::CloseEngine()
{
	Unload();
	if (m_impl->mp4Ready)
	{
		ma_resource_manager_uninit(&m_impl->mp4);
		m_impl->mp4Ready = false;
	}
	if (m_impl->engineReady)
	{
		ma_engine_uninit(&m_impl->engine);
		m_impl->engineReady = false;
	}
}

void AudioPlayer::SetVolume(int percent)
{
	m_volume = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
	if (m_impl->engineReady)
	{
		ma_engine_set_volume(&m_impl->engine, static_cast<float>(m_volume) / 100.0f);
	}
}

void AudioPlayer::SetDevice(std::string const& name)
{
	if (name != m_deviceName)
	{
		m_deviceName = name;
		m_reopen = true;
	}
}

std::vector<std::string> AudioPlayer::ListDevices()
{
	std::vector<std::string> names;
	ma_device_info* devices{ nullptr };
	ma_uint32 count{ 0 };
	if (m_impl->contextReady &&
		ma_context_get_devices(&m_impl->context, &devices, &count, nullptr, nullptr) == MA_SUCCESS)
	{
		for (ma_uint32 i = 0; i < count; ++i)
		{
			names.emplace_back(devices[i].name);
		}
	}
	return names;
}

AudioPlayer::~AudioPlayer()
{
	CloseEngine();
	if (m_impl->contextReady)
	{
		ma_context_uninit(&m_impl->context);
	}
}

bool AudioPlayer::Load(std::string const& file)
{
	auto logger = spdlog::get("miniplayer");

	// Also retried here after a failure, so a USB sound card that shows up
	// late does not need a restart.
	if ((m_reopen || !m_impl->engineReady) && !OpenEngine())
	{
		return false;
	}

	Unload();

	// Stream rather than decode up front: fully decoding an 11 minute mp3 costs
	// several seconds of silence before the lights start and a few hundred MB of
	// PCM. miniaudio reads ahead on its own job thread, so the frame loop is not
	// exposed to disk latency.
	int const result = Mp4Decoder::Handles(file) ? LoadMp4(file)
		: ma_sound_init_from_file(&m_impl->engine, file.c_str(), MA_SOUND_FLAG_STREAM, nullptr, nullptr, &m_impl->sound);

	if (result != MA_SUCCESS)
	{
		Unload();
		if (logger) logger->error("Unable to load media file ({}): {}", result, file);
		return false;
	}

	m_impl->soundReady = true;
	m_loaded = true;
	return true;
}

int AudioPlayer::LoadMp4(std::string const& file)
{
	if (!m_impl->mp4Ready)
	{
		ma_decoding_backend_vtable* backends[]{ Mp4Decoder::Backend() };
		ma_resource_manager_config config = ma_resource_manager_config_init();
		config.decodedFormat = ma_format_f32;
		config.decodedSampleRate = ma_engine_get_sample_rate(&m_impl->engine);
		config.ppCustomDecodingBackendVTables = backends;
		config.customDecodingBackendCount = 1;
		if (ma_result const result = ma_resource_manager_init(&config, &m_impl->mp4); result != MA_SUCCESS)
		{
			return result;
		}
		m_impl->mp4Ready = true;
	}
	if (ma_result const result = ma_resource_manager_data_source_init(&m_impl->mp4, file.c_str(),
			MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_STREAM, nullptr, &m_impl->stream); result != MA_SUCCESS)
	{
		return result;
	}
	m_impl->streamReady = true;
	return ma_sound_init_from_data_source(&m_impl->engine, &m_impl->stream, 0, nullptr, &m_impl->sound);
}

void AudioPlayer::Unload()
{
	if (m_impl->soundReady)
	{
		ma_sound_uninit(&m_impl->sound);
		m_impl->soundReady = false;
	}
	if (m_impl->streamReady)
	{
		ma_resource_manager_data_source_uninit(&m_impl->stream);
		m_impl->streamReady = false;
	}
	m_loaded = false;
}

bool AudioPlayer::Play()
{
	if (!m_loaded)
	{
		return false;
	}
	return ma_sound_start(&m_impl->sound) == MA_SUCCESS;
}

void AudioPlayer::Stop()
{
	if (m_loaded)
	{
		ma_sound_stop(&m_impl->sound);
	}
}

bool AudioPlayer::IsPlaying() const
{
	return m_loaded && ma_sound_is_playing(&m_impl->sound) == MA_TRUE;
}

uint64_t AudioPlayer::GetPositionMS() const
{
	if (!m_loaded)
	{
		return 0;
	}

	ma_uint64 cursor{ 0 };
	if (ma_sound_get_cursor_in_pcm_frames(&m_impl->sound, &cursor) != MA_SUCCESS)
	{
		return 0;
	}

	// The cursor counts frames of the engine's output, not of the source file.
	ma_uint32 const rate = ma_engine_get_sample_rate(&m_impl->engine);
	if (rate == 0)
	{
		return 0;
	}
	return (cursor * 1000ULL) / rate;
}

uint64_t AudioPlayer::GetDurationMS() const
{
	if (!m_loaded)
	{
		return 0;
	}

	float seconds{ 0.0f };
	if (ma_sound_get_length_in_seconds(&m_impl->sound, &seconds) != MA_SUCCESS)
	{
		return 0;
	}
	return static_cast<uint64_t>(seconds * 1000.0f);
}

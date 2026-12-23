#include "MultisyncFollower.h"

#include "../outputs/SyncPacket.h"
#include "../players/SequencePlayer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace std::chrono_literals;

namespace
{
	// How far back packets count towards the position of the player.
	constexpr auto kWindow = 2s;

	// More than this and the player really is somewhere else.
	constexpr auto kJump = 150ms;
}

MultisyncFollower::MultisyncFollower(SequencePlayer& player, std::mutex& mutex,
	std::function<std::string(std::string const&)> find) :
	m_player(player), m_mutex(mutex), m_find(std::move(find)), m_logger(spdlog::get("miniplayer"))
{
}

void MultisyncFollower::OnPacket(uint8_t const* data, size_t length, std::string const& from, Clock::time_point arrival)
{
	constexpr size_t nameAt = sizeof(ControlPkt) + offsetof(SyncPkt, filename);
	if (!m_enabled || length <= nameAt)
	{
		return;
	}
	SyncPkt packet;
	memcpy(&packet, data + sizeof(ControlPkt), sizeof(packet));
	if (packet.fileType != SYNC_FILE_SEQ)
	{
		return;
	}
	// The name may or may not be terminated, and may have a folder in front.
	std::string name(reinterpret_cast<char const*>(data + nameAt), length - nameAt);
	name.resize(std::min(name.size(), name.find('\0')));
	if (auto const slash = name.find_last_of("/\\"); slash != std::string::npos)
	{
		name.erase(0, slash + 1);
	}
	if (name.empty())
	{
		return;
	}

	if (packet.pktType == SYNC_PKT_STOP)
	{
		if (name == m_current)
		{
			std::lock_guard const lock(m_mutex);
			if (m_enabled)
			{
				m_player.StopSequence();
				m_player.SetLastError({});
			}
			m_current.clear();
		}
		return;
	}
	if (packet.pktType != SYNC_PKT_START && packet.pktType != SYNC_PKT_SYNC)
	{
		return;
	}

	bool const start = packet.pktType == SYNC_PKT_START;
	float const seconds = start || !std::isfinite(packet.secondsElapsed) ? 0.0f : std::clamp(packet.secondsElapsed, 0.0f, 86400.0f);
	auto const position = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
	if (start || name != m_current)
	{
		m_samples.clear();
	}
	auto const zero = EstimateZero(arrival - position, arrival);

	if (name == m_current)
	{
		if (m_player.IsPlaying())
		{
			m_player.SetMasterZero(zero);
			return;
		}
		// It ended here a moment before it did there, or it cannot be played.
		if (!start && (position + 500ms >= m_duration || arrival < m_retryAt))
		{
			return;
		}
	}
	// Also for a sync without a start: this player was switched on during it.
	Begin(name, from, zero);
}

MultisyncFollower::Clock::time_point MultisyncFollower::EstimateZero(Clock::time_point zero, Clock::time_point arrival)
{
	// A packet can be held up on its way but never be early, so the earliest
	// start any of the last few points to is the best guess.
	while (!m_samples.empty() && arrival - m_samples.front().Arrival > kWindow)
	{
		m_samples.pop_front();
	}
	auto best = zero;
	for (auto const& sample : m_samples)
	{
		best = std::min(best, sample.Zero);
	}
	if (zero - best > kJump)
	{
		m_samples.clear();
		best = zero;
	}
	m_samples.push_back({ arrival, zero });
	return best;
}

void MultisyncFollower::Begin(std::string const& name, std::string const& from, Clock::time_point zero)
{
	std::lock_guard const lock(m_mutex);
	if (!m_enabled)
	{
		return;
	}
	m_current = name;
	m_master = from;
	m_duration = 24h; // not known unless it loads
	m_retryAt = Clock::now() + 5s;

	std::string const path = m_find(name);
	if (path.empty())
	{
		m_player.StopSequence();
		m_player.SetLastError(from + " plays " + name + ", which is not on this player. Send it here with FPP Connect.");
		m_logger->warn("{} plays {}, which is not here", from, name);
		return;
	}
	if (m_player.FollowSequence(path, zero))
	{
		m_duration = std::chrono::milliseconds(m_player.GetDurationMS());
		m_logger->info("Following {} on {}", from, name);
	}
}

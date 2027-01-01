#ifndef SEQUENCEPLAYER_H
#define SEQUENCEPLAYER_H

#include "../fseq/FSEQFile.h"

#include "../audio/AudioPlayer.h"
#include "../outputs/OutputManager.h"
#include "../outputs/SyncManager.h"

#include "spdlog/spdlog.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <chrono>
#include <string>
#include <thread>

#define FPPD_MAX_CHANNELS (8192 * 1024)
#define DATA_DUMP_SIZE 28

enum class SeqType
{
    Animation,
    Music
};

enum class PlaybackStatus
{
    Playing,
    Loading,
    Stopped
};

class SequencePlayer
{

public:
    SequencePlayer();
    ~SequencePlayer();

    SequencePlayer(SequencePlayer const&) = delete;
    SequencePlayer& operator=(SequencePlayer const&) = delete;

    void LoadConfigs(std::string const& configPath);

    // Returns false, with the reason in GetLastError(), if it did not start.
    bool LoadSequence(std::string const& sequencePath, std::string const& mediaPath = std::string());

    // Plays a sequence without its audio, in step with a player elsewhere.
    // zero is when that one was at its first frame.
    bool FollowSequence(std::string const& sequencePath, std::chrono::steady_clock::time_point zero);

    // Corrects it. Safe from any thread while playing.
    void SetMasterZero(std::chrono::steady_clock::time_point zero)
    {
        m_masterZero = std::chrono::duration_cast<std::chrono::microseconds>(zero.time_since_epoch()).count();
    }

    // Stops playback and blocks until the playback thread has finished.
    void StopSequence();

    void LoadOutputs();
    void SetSerialPorts(std::map<std::string, std::string> ports);
    void SetColorlight(ColorlightSettings const& settings);
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> GetSerialOutputs() const { return m_outputManager->GetSerialOutputs(); }
    [[nodiscard]] std::string GetChannelRanges() const { return m_outputManager->GetChannelRanges(); }
    // The network outputs are the ones FPP Connect sent.
    [[nodiscard]] bool HasFppOutputs() const { return m_fppOutputs; }

    void SendSync(uint32_t frameIdx);

    // Takes effect from the next sequence.
    void SetMultisync(bool enabled) { m_multisync = enabled; }

    // Re-reads the controller setup, now if idle or before the next sequence.
    void ReloadOutputs();

    [[nodiscard]] AudioPlayer& Audio() { return *m_audio; }
    [[nodiscard]] std::string const& GetLastError() const { return m_lastError; }
    void SetLastError(std::string error) { m_lastError = std::move(error); }

    [[nodiscard]] bool IsPlaying() const { return m_playing; }

    [[nodiscard]] uint32_t GetDurationMS() const { return m_seqMSDuration; }
    [[nodiscard]] std::string const& GetSequenceName() const { return m_seqFileName; }
    [[nodiscard]] std::string const& GetMediaName() const { return m_mediaName; }
    [[nodiscard]] bool IsMusic() const { return m_seqType == SeqType::Music; }

    // For a live status display: how far into the sequence playback is right
    // now, independent of whether it is animation- or audio-clocked.
    [[nodiscard]] uint32_t GetCurrentFrame() const { return m_currentFrame; }
    [[nodiscard]] uint32_t GetTotalFrames() const { return m_numberofFrame; }
    [[nodiscard]] int GetStepTimeMS() const { return m_seqStepTime; }

    // Wall-clock time PlaySequence() started, for showing real start/end
    // times rather than only an elapsed/total counter.
    [[nodiscard]] std::chrono::system_clock::time_point GetStartedAt() const { return m_startedAt; }

    [[nodiscard]] uint64_t GetChannelCount() const { return m_outputManager ? m_outputManager->getChannelCount() : 0; }
    [[nodiscard]] size_t GetOutputCount() const { return m_outputManager ? m_outputManager->GetOutputCount() : 0; }

private:
    bool Load(std::string const& sequencePath, std::string const& mediaPath);
    bool PlaySequence();
    bool LoadSeqFile(std::string const& sequencePath);

    // Runs on m_playbackThread until the sequence ends or m_playing clears.
    void PlaybackLoop();

    // Reads one frame from the fseq and pushes it to every output.
    void OutputFrame(uint32_t frame);

    // Sends a frame of zeros so the props do not hold their last colour.
    void Blackout();

    // Releases outputs and audio. Called once, from the playback thread.
    void Shutdown();

    std::string m_showFolder;
    std::string m_seqFileName;
    std::string m_mediaFile;
    std::string m_mediaName;
    std::unique_ptr<FSEQFile> m_seqFile{nullptr};
    std::string m_lastError;
    bool m_multisync{ false };
    bool m_reloadOutputs{ false };
    bool m_following{ false };
    std::atomic<int64_t> m_masterZero{ 0 }; // microseconds of the steady clock
    bool m_fppOutputs{ false };
    std::map<std::string, std::string> m_serialPorts;
    ColorlightSettings m_colorlight;
    uint32_t m_seqMSDuration{0};
    uint32_t m_numberofFrame{0};

    int m_seqStepTime{0};

    SeqType m_seqType { SeqType::Animation };

    std::atomic_bool m_playing{ false };
    std::atomic<uint32_t> m_currentFrame{ 0 };
    std::chrono::system_clock::time_point m_startedAt{};
    std::thread m_playbackThread;

    // getFrame() hands back ownership, so this must not be a raw pointer:
    // overwriting it every frame leaked one FrameData per frame.
    std::unique_ptr<FSEQFile::FrameData> m_lastFrameData{nullptr};

    std::unique_ptr<AudioPlayer> m_audio{nullptr};

    std::unique_ptr<OutputManager> m_outputManager{nullptr};

    std::unique_ptr<SyncManager> m_syncManager{nullptr};

    std::shared_ptr<spdlog::logger> m_logger{ nullptr };

    char m_seqData[FPPD_MAX_CHANNELS];
};

#endif

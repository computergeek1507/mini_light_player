#ifndef AUDIOPLAYER_H
#define AUDIOPLAYER_H

#include <cstdint>
#include <memory>
#include <atomic>
#include <string>
#include <vector>

// Thin wrapper over miniaudio. The playback cursor is the master clock for
// musical sequences, so the lights follow the audio rather than a free-running
// timer that would slowly drift out of sync.
class AudioPlayer
{
public:
    AudioPlayer();
    ~AudioPlayer();

    AudioPlayer(AudioPlayer const&) = delete;
    AudioPlayer& operator=(AudioPlayer const&) = delete;

    // Decodes the file up front so seeking and cursor reads are cheap.
    bool Load(std::string const& file);
    void Unload();

    bool Play();
    void Stop();

    [[nodiscard]] bool IsPlaying() const;

    // Current playback position. Only meaningful while playing.
    [[nodiscard]] uint64_t GetPositionMS() const;

    [[nodiscard]] uint64_t GetDurationMS() const;

    // 0-100, applied immediately.
    void SetVolume(int percent);

    // Empty for the system default. Takes effect at the next Load().
    void SetDevice(std::string const& name);
    [[nodiscard]] std::vector<std::string> ListDevices();

    // Reopens the device at the next Load(). Safe from the playback thread.
    void RequestReopen() { m_reopen = true; }

    [[nodiscard]] bool IsLoaded() const { return m_loaded; }

private:
    int LoadMp4(std::string const& file);
    bool OpenEngine();
    void CloseEngine();

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    bool m_loaded{ false };
    int m_volume{ 100 };
    std::string m_deviceName;
    std::atomic_bool m_reopen{ false };
};

#endif

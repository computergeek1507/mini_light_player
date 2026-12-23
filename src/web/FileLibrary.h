#ifndef FILELIBRARY_H
#define FILELIBRARY_H

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

enum class FileKind
{
    Sequence,
    Audio,
    Networks,
    Universes,
    Unsupported
};

struct ShowFile
{
    std::string Path; // relative to the show folder, with forward slashes
    std::string Name;
    FileKind Kind{ FileKind::Unsupported };
    uint64_t Size{ 0 };
    int64_t Modified{ 0 }; // only meaningful for comparing

    // Sequences only.
    uint32_t DurationMS{ 0 };
    uint32_t Channels{ 0 };
    std::string Media; // bare name of the audio recorded in the fseq
};

// The sequences and audio in the show folder. Thread safe.
class FileLibrary
{
public:
    // FPP's name for its network outputs. When present, they are used in
    // place of the ones in xlights_networks.xml.
    static constexpr char const* kUniversesFile = "co-universes.json";

    explicit FileLibrary(std::filesystem::path root);

    [[nodiscard]] std::vector<ShowFile> List();

    // Only answers for a path that List() would return, so nothing outside the
    // show folder can be reached through it.
    [[nodiscard]] std::optional<std::filesystem::path> Find(std::string const& relativePath);

    [[nodiscard]] static FileKind KindOf(std::string const& name);

    // Rejects anything that is not a plain, portable file name.
    [[nodiscard]] static bool IsSafeName(std::string const& name);

    // A fresh path to receive an upload, on the same disk as its destination.
    [[nodiscard]] std::filesystem::path NewUploadPath();

    // Where an upload that arrives in pieces is put together.
    [[nodiscard]] std::filesystem::path PartialUploadPath(std::string const& name);

    // Returns an error, empty if the document lists network outputs.
    [[nodiscard]] static std::string CheckUniverses(nlohmann::json const& doc);

    // Checks a finished upload and moves it into place, over an existing file
    // of the same name if there is one. Returns an error, empty on success.
    std::string Accept(std::filesystem::path const& upload, std::string const& name);

    [[nodiscard]] std::filesystem::path const& Root() const { return m_root; }

private:
    void ReadSequenceInfo(std::filesystem::path const& path, ShowFile& file);

    std::filesystem::path m_root;
    std::mutex m_mutex;
    std::map<std::string, ShowFile> m_cache;
    unsigned m_uploadCounter{ 0 };
};

#endif

#include "Game/InputRecord.h"

#include <array>
#include <cstring>
#include <iterator>

namespace
{
    constexpr char kMagic[8] = { 'M', 'Y', 'G', 'I', 'N', 'P', 'U', 'T' };

    template <class T>
    void Put(uint8_t*& out, T value)
    {
        std::memcpy(out, &value, sizeof(T));
        out += sizeof(T);
    }

    template <class T>
    T Get(const uint8_t*& in)
    {
        T value{};
        std::memcpy(&value, in, sizeof(T));
        in += sizeof(T);
        return value;
    }
}

bool Game::InputRecordWriter::Open(const std::filesystem::path& path, uint32_t stepsPerSecond, std::string& error, const InputRecordMeta& meta)
{
    m_file.open(path, std::ios::binary | std::ios::trunc);
    if (!m_file)
    {
        error = "cannot open for writing";
        return false;
    }
    std::array<uint8_t, kInputRecordHeaderBytes> header{};
    uint8_t* out = header.data();
    std::memcpy(out, kMagic, sizeof(kMagic));
    out += sizeof(kMagic);
    Put<uint32_t>(out, kInputRecordVersion);
    Put<uint32_t>(out, stepsPerSecond);
    Put<uint32_t>(out, kInputRecordEntryBytes);
    Put<uint32_t>(out, meta.timeLimitMs);
    Put<uint64_t>(out, (meta.startPhase & 0xffff'ffffull) | (static_cast<uint64_t>(meta.level) << 32));
    m_file.write(reinterpret_cast<const char*>(header.data()), header.size());
    m_count = 0;
    return static_cast<bool>(m_file);
}

void Game::InputRecordWriter::Append(const TickInput& input, uint64_t stateHash)
{
    std::array<uint8_t, kInputRecordEntryBytes> entry{};
    uint8_t* out = entry.data();
    Put<uint32_t>(out, input.buttons);
    Put<uint32_t>(out, input.pressed);
    Put<int32_t>(out, input.mouseDx);
    Put<int32_t>(out, input.mouseDy);
    Put<uint64_t>(out, stateHash);
    m_file.write(reinterpret_cast<const char*>(entry.data()), entry.size());
    ++m_count;
}

bool Game::InputRecordWriter::Close()
{
    if (!m_file.is_open())
    {
        return true;
    }
    m_file.flush();
    const bool ok = static_cast<bool>(m_file);
    m_file.close();
    return ok;
}

bool Game::LoadInputRecording(const std::filesystem::path& path, InputRecording& out, std::string& error)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        error = "cannot open";
        return false;
    }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (bytes.size() < kInputRecordHeaderBytes || std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0)
    {
        error = "not an input record (magic)";
        return false;
    }
    const uint8_t* in = bytes.data() + sizeof(kMagic);
    const uint32_t version = Get<uint32_t>(in);
    const uint32_t stepsPerSecond = Get<uint32_t>(in);
    const uint32_t entryBytes = Get<uint32_t>(in);
    const uint32_t timeLimitMs = Get<uint32_t>(in);
    const uint64_t startWord = Get<uint64_t>(in);
    if (version != kInputRecordVersion || entryBytes != kInputRecordEntryBytes || stepsPerSecond == 0)
    {
        error = "unsupported version or entry size";
        return false;
    }
    const size_t body = bytes.size() - kInputRecordHeaderBytes;
    if (body % kInputRecordEntryBytes != 0)
    {
        error = "truncated entry";
        return false;
    }
    out.stepsPerSecond = stepsPerSecond;
    out.meta = { timeLimitMs, startWord & 0xffff'ffffull, static_cast<uint32_t>(startWord >> 32) };
    out.entries.resize(body / kInputRecordEntryBytes);
    in = bytes.data() + kInputRecordHeaderBytes;
    for (InputRecordEntry& entry : out.entries)
    {
        entry.input.buttons = Get<uint32_t>(in);
        entry.input.pressed = Get<uint32_t>(in);
        entry.input.mouseDx = Get<int32_t>(in);
        entry.input.mouseDy = Get<int32_t>(in);
        entry.stateHash = Get<uint64_t>(in);
    }
    return true;
}

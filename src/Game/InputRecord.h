#pragma once

#include "Game/TickInput.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// 스텝 입력 기록과 재생 (M9-2, 결정 0054). 결정론 테스트의 원자료다.
//
// 파일 (리틀 엔디언, 고정 크기):
//   머리 32 B: "MYGINPUT"(8) | 버전 u32 = 1 | 초당 스텝 수 u32 | 기록 한 칸 크기 u32 = 24 | 제한 시간 ms u32 (0 = 레벨 값) | 시작 상태 u64
//   (M9-4 결정 0063: 예약이던 두 칸을 쓴다. 0이면 Free = 규칙 없는 M9-3 월드라 그전에 기록한 파일이 그대로 읽힌다)
//   시작 상태 u64: 아래 32비트 = GamePhase 번호, 위 32비트 = 레벨 번호 (M11-1 결정 0081: LevelId, 0 = 그레이박스). 위 비트는 전에 늘 0이었으므로
//   형식 버전 1 그대로 M9~M10 기록이 그레이박스 기록으로 읽힌다.
//   스텝마다 24 B: buttons u32 | pressed u32 | mouseDx i32 | mouseDy i32 | 그 스텝 뒤 월드 해시 u64
// 해시를 같이 남겨 재생이 스텝마다 비교하고, 어긋나면 처음 어긋난 스텝을 알린다.
namespace Game
{
    struct InputRecordEntry
    {
        TickInput input;
        uint64_t stateHash = 0;
    };

    // 재생이 월드를 같은 처음 상태에서 시작하려고 필요한 값 (머리의 두 칸). 파일에서 startPhase와 level은 u64 하나다.
    struct InputRecordMeta
    {
        uint32_t timeLimitMs = 0;
        uint64_t startPhase = 0;
        // LevelId 번호. 읽은 값이 아는 레벨인지는 부르는 쪽이 본다 (IsKnownLevel).
        uint32_t level = 0;
    };

    struct InputRecording
    {
        uint32_t stepsPerSecond = 0;
        InputRecordMeta meta;
        std::vector<InputRecordEntry> entries;
    };

    class InputRecordWriter
    {
    public:
        bool Open(const std::filesystem::path& path, uint32_t stepsPerSecond, std::string& error, const InputRecordMeta& meta = {});
        void Append(const TickInput& input, uint64_t stateHash);
        // 버퍼를 비우고 닫는다. 쓰기 실패가 있었으면 false.
        bool Close();
        bool IsOpen() const { return m_file.is_open(); }
        uint64_t Count() const { return m_count; }

    private:
        std::ofstream m_file;
        uint64_t m_count = 0;
    };

    bool LoadInputRecording(const std::filesystem::path& path, InputRecording& out, std::string& error);

    constexpr uint32_t kInputRecordVersion = 1;
    constexpr uint32_t kInputRecordHeaderBytes = 32;
    constexpr uint32_t kInputRecordEntryBytes = 24;
}

#pragma once

#include <filesystem>

// 캐릭터·충돌 오프라인 측정 (M9-3, 결정 0055~0058). --loop-bench DIR이 시간 처리 측정(GameLoopBench) 뒤에 부른다.
// 창과 GPU 없이 그레이박스 레벨에서 돈다. CSV: character-tick-cost.csv, character-methods.csv, character-tunnel.csv,
// character-ground.csv, character-jump.csv, character-max-steps.csv, character-camera.csv.
namespace Game
{
    void RunCharacterBench(const std::filesystem::path& dir);
}

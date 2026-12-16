#include "Game/Level.h"

const char* Game::LevelName(LevelId level)
{
    return level == LevelId::Sponza ? "sponza" : "greybox";
}

bool Game::ParseLevel(std::wstring_view name, LevelId& out)
{
    if (name == L"greybox")
    {
        out = LevelId::Greybox;
        return true;
    }
    if (name == L"sponza")
    {
        out = LevelId::Sponza;
        return true;
    }
    return false;
}

const Game::LevelData& Game::GetLevel(LevelId level)
{
    return level == LevelId::Sponza ? Levels::Sponza() : Levels::Greybox();
}

Game::Aabb Game::ItemBounds(const LevelData& level, uint32_t index)
{
    const Math::Vec3 center = level.items[index];
    return { center - Math::Vec3(kItemHalf), center + Math::Vec3(kItemHalf) };
}

#pragma once

#include <app/ui/window_base.hpp>

namespace app::ui {

/// @brief Lists the RetroAchievements achievements of the loaded game, with their badges.
class AchievementsWindow : public WindowBase {
public:
    AchievementsWindow(SharedContext &context);

protected:
    void PrepareWindow() override;
    void DrawContents() override;
};

} // namespace app::ui

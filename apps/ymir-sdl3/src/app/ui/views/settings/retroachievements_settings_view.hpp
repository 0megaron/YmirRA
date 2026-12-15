#pragma once

#include "settings_view_base.hpp"

#include <string>

namespace app::ui {

class RetroAchievementsSettingsView : public SettingsViewBase {
public:
    RetroAchievementsSettingsView(SharedContext &context);

    void Display();

private:
    bool m_initialized = false;
    std::string m_username;
    std::string m_password; // kept only while typing; cleared as soon as the login is submitted
};

} // namespace app::ui

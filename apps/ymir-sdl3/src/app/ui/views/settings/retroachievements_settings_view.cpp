#include "retroachievements_settings_view.hpp"

#include <app/services/retroachievements_service.hpp>

#include <app/ui/widgets/common_widgets.hpp>

#include <app/imgui_data.hpp>

#include <misc/cpp/imgui_stdlib.h>

#include <fmt/format.h>

namespace app::ui {

RetroAchievementsSettingsView::RetroAchievementsSettingsView(SharedContext &context)
    : SettingsViewBase(context) {}

void RetroAchievementsSettingsView::Display() {
    using LoginState = services::RetroAchievementsService::LoginState;

    const YmirImGuiData *imguiData = GetYmirImGuiData();
    auto &settings = GetSettings().retroAchievements;
    auto &service = m_context.serviceLocator.GetRequired<services::RetroAchievementsService>();

    if (!m_initialized) {
        m_username = settings.username;
        m_initialized = true;
    }

    const auto status = service.GetStatus();
    const bool loggedIn = status.state == LoginState::LoggedIn;
    const bool loggingIn = status.state == LoginState::LoggingIn;

    // -----------------------------------------------------------------------------------------------------------------

    ImGui::PushFont(imguiData->fonts.sansSerif.bold, imguiData->fontSizes.large);
    ImGui::SeparatorText("RetroAchievements");
    ImGui::PopFont();

    MakeDirty(ImGui::Checkbox("Enable RetroAchievements", &settings.enabled));
    widgets::ExplanationTooltip("Logs in to your RetroAchievements account automatically when Ymir starts.");

    ImGui::TextWrapped("Work in progress: for now Ymir can only log in to your account. "
                       "Achievements are not tracked yet.");

    // -----------------------------------------------------------------------------------------------------------------

    ImGui::PushFont(imguiData->fonts.sansSerif.bold, imguiData->fontSizes.large);
    ImGui::SeparatorText("Account");
    ImGui::PopFont();

    if (loggedIn) {
        ImGui::TextUnformatted(fmt::format("Logged in as {} ({} points)", status.displayName, status.score).c_str());
        if (ImGui::Button("Log out")) {
            service.Logout();
            m_password.clear();
        }
    } else {
        ImGui::BeginDisabled(loggingIn);

        ImGui::InputText("Username", &m_username);
        ImGui::InputText("Password", &m_password, ImGuiInputTextFlags_Password);

        const bool canLogIn = !m_username.empty() && !m_password.empty();
        ImGui::BeginDisabled(!canLogIn);
        if (ImGui::Button("Log in")) {
            service.LoginWithPassword(m_username, m_password);
            m_password.clear(); // never keep the password around once it has been submitted
        }
        ImGui::EndDisabled();

        ImGui::EndDisabled();

        if (loggingIn) {
            ImGui::SameLine();
            ImGui::TextUnformatted("Logging in...");
        }
    }

    if (!status.message.empty()) {
        ImGui::TextWrapped("%s", status.message.c_str());
    }

    ImGui::Spacing();
    ImGui::TextWrapped("Your password is never saved. Ymir only stores an access token in its configuration file "
                       "(Ymir.toml), which anyone with access to that file could use to act on your account.");
}

} // namespace app::ui

#include "achievements_window.hpp"

#include <app/services/retroachievements_service.hpp>

#include <app/imgui_data.hpp>

#include <fmt/format.h>

#include <algorithm>

namespace app::ui {

AchievementsWindow::AchievementsWindow(SharedContext &context)
    : WindowBase(context) {

    m_windowConfig.name = "Achievements";
}

void AchievementsWindow::PrepareWindow() {
    const YmirImGuiData *imguiData = GetYmirImGuiData();
    auto *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(520 * imguiData->displayScale, 560 * imguiData->displayScale),
                             ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(360 * imguiData->displayScale, 260 * imguiData->displayScale),
                                        ImVec2(vp->Size.x, vp->Size.y));
}

void AchievementsWindow::DrawContents() {
    using GameState = services::RetroAchievementsService::GameState;

    const YmirImGuiData *imguiData = GetYmirImGuiData();
    auto &service = m_context.serviceLocator.GetRequired<services::RetroAchievementsService>();

    const auto status = service.GetStatus();
    if (status.gameState != GameState::Loaded) {
        ImGui::TextWrapped("No game with achievements is loaded. Log in and load a game from the RetroAchievements "
                           "tab of the settings window.");
        return;
    }

    auto achievements = service.GetAchievements();
    // Unlocked first, then locked ones by point value; keeps the order from the server otherwise
    std::stable_sort(achievements.begin(), achievements.end(), [](const auto &a, const auto &b) {
        if (a.unlocked != b.unlocked) {
            return a.unlocked;
        }
        return !a.unlocked && a.points > b.points;
    });

    uint32_t unlockedCount = 0, unlockedPoints = 0, totalPoints = 0;
    for (const auto &a : achievements) {
        totalPoints += a.points;
        if (a.unlocked) {
            ++unlockedCount;
            unlockedPoints += a.points;
        }
    }

    ImGui::PushFont(imguiData->fonts.sansSerif.bold, imguiData->fontSizes.xlarge);
    ImGui::TextWrapped("%s", status.gameTitle.c_str());
    ImGui::PopFont();

    const float fraction = achievements.empty() ? 0.0f
                                                : static_cast<float>(unlockedCount) / static_cast<float>(achievements.size());
    const std::string summary = fmt::format("{} / {} achievements  ·  {} / {} points", unlockedCount,
                                            achievements.size(), unlockedPoints, totalPoints);
    ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, 0.0f), summary.c_str());
    ImGui::Spacing();

    if (achievements.empty()) {
        ImGui::TextUnformatted("Loading achievements...");
        return;
    }

    const float iconSize = 48.0f * imguiData->displayScale;
    if (ImGui::BeginChild("##achievement_list", ImVec2(0.0f, 0.0f))) {
        for (const auto &a : achievements) {
            ImGui::PushID(static_cast<int>(a.id));

            const ImTextureID texture = service.GetImage(a.iconUrl);
            const ImVec2 cursor = ImGui::GetCursorScreenPos();
            if (texture != 0) {
                ImGui::Image(texture, ImVec2(iconSize, iconSize));
            } else {
                ImGui::Dummy(ImVec2(iconSize, iconSize));
            }

            ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::PushFont(imguiData->fonts.sansSerif.bold, imguiData->fontSizes.large);
            ImGui::Text("%s  (%u pts)", a.title.c_str(), a.points);
            ImGui::PopFont();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
            ImGui::TextWrapped("%s", a.description.c_str());
            ImGui::PopTextWrapPos();
            if (a.unlocked) {
                ImGui::TextColored(ImVec4(0.30f, 0.80f, 0.40f, 1.0f), "Unlocked");
            }
            ImGui::EndGroup();

            // Keep rows at least as tall as the icon
            if (ImGui::GetCursorScreenPos().y < cursor.y + iconSize) {
                ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, cursor.y + iconSize));
            }
            ImGui::Separator();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

} // namespace app::ui

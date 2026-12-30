#include "ui/ui_main/actions_panel.h"

#include "bess_core/g_app_context.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "common/helpers.h"
#include "imgui.h"
#include "ui/icons/CodIcons_Remapped.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Bess::UI {
    namespace {
        using Core::ActionSystem::ActionDesc;
        using Core::ActionSystem::ActionScope;
        using Core::ActionSystem::ActionTrigger;
        using Core::ActionSystem::MetaKey;

        constexpr float kRowPadX = 12.f;
        constexpr float kRowPadY = 8.f;
        constexpr float kAccentWidth = 3.f;
        constexpr float kChipPadX = 7.f;
        constexpr float kChipPadY = 2.f;
        constexpr float kChipGap = 5.f;
        constexpr float kClusterGap = 8.f;
        constexpr float kScopeGap = 12.f;

        enum class ScopeFilter : uint8_t {
            all = 0,
            app = 1,
            project = 2,
            scene = 3,
        };

        struct Palette {
            ImU32 text = 0;
            ImU32 muted = 0;
            ImU32 separator = 0;
            ImU32 hover = 0;
            ImU32 keyBackground = 0;
            ImU32 keyBorder = 0;
            ImU32 manualBackground = 0;
            ImU32 manualBorder = 0;
        };

        struct BindingView {
            bool manual = false;
            bool unbound = false;
            std::vector<std::string> caps;
            std::string qualifier;
            std::string summary;
        };

        struct ActionRow {
            const ActionDesc *action = nullptr;
            BindingView binding;
        };

        Palette makePalette() {
            const ImVec4 frame = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
            const ImVec4 keyBackground(std::min(frame.x + 0.10f, 1.f),
                                       std::min(frame.y + 0.10f, 1.f),
                                       std::min(frame.z + 0.10f, 1.f),
                                       1.f);
            const ImVec4 keyBorder(std::min(keyBackground.x + 0.12f, 1.f),
                                   std::min(keyBackground.y + 0.12f, 1.f),
                                   std::min(keyBackground.z + 0.12f, 1.f),
                                   1.f);

            Palette palette;
            palette.text = ImGui::GetColorU32(ImGuiCol_Text);
            palette.muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            palette.separator = ImGui::GetColorU32(ImGuiCol_Separator);
            palette.hover = ImGui::GetColorU32(ImGuiCol_HeaderHovered);
            palette.keyBackground = ImGui::GetColorU32(keyBackground);
            palette.keyBorder = ImGui::GetColorU32(keyBorder);
            palette.manualBackground = ImGui::GetColorU32(ImGuiCol_Header);
            palette.manualBorder = ImGui::GetColorU32(ImGuiCol_Border);
            return palette;
        }

        const char *scopeLabel(ActionScope scope) {
            switch (scope) {
            case ActionScope::none:
                break;
            case ActionScope::app:
                return "App";
            case ActionScope::project:
                return "Project";
            case ActionScope::scene:
                return "Scene";
            }
            return "Unknown";
        }

        ImU32 scopeTextColor(ActionScope scope) {
            switch (scope) {
            case ActionScope::none:
                break;
            case ActionScope::app:
                return ImGui::GetColorU32(ImVec4(0.62f, 0.78f, 0.98f, 1.f));
            case ActionScope::project:
                return ImGui::GetColorU32(ImVec4(0.95f, 0.78f, 0.46f, 1.f));
            case ActionScope::scene:
                return ImGui::GetColorU32(ImVec4(0.55f, 0.84f, 0.66f, 1.f));
            }
            return ImGui::GetColorU32(ImGuiCol_TextDisabled);
        }

        ImU32 scopeFillColor(ActionScope scope) {
            switch (scope) {
            case ActionScope::none:
                break;
            case ActionScope::app:
                return ImGui::GetColorU32(ImVec4(0.45f, 0.65f, 0.95f, 0.22f));
            case ActionScope::project:
                return ImGui::GetColorU32(ImVec4(0.93f, 0.72f, 0.35f, 0.22f));
            case ActionScope::scene:
                return ImGui::GetColorU32(ImVec4(0.40f, 0.78f, 0.55f, 0.22f));
            }
            return ImGui::GetColorU32(ImGuiCol_FrameBg);
        }

        std::string keyLabel(KeyCode key) {
            const auto value = static_cast<int>(key);
            if (value >= '0' && value <= '9') {
                return std::string(1, static_cast<char>(value));
            }
            if (value >= 'A' && value <= 'Z') {
                return std::string(1, static_cast<char>(value));
            }
            if (value >= static_cast<int>(KeyCode::f1) &&
                value <= static_cast<int>(KeyCode::f12)) {
                const int index = value - static_cast<int>(KeyCode::f1) + 1;
                return std::format("F{}", index);
            }

            switch (key) {
            case KeyCode::space:
                return "Space";
            case KeyCode::apostrophe:
                return "'";
            case KeyCode::comma:
                return ",";
            case KeyCode::minus:
                return "-";
            case KeyCode::period:
                return ".";
            case KeyCode::slash:
                return "/";
            case KeyCode::semicolon:
                return ";";
            case KeyCode::equal:
                return "=";
            case KeyCode::questionMark:
                return "?";
            case KeyCode::leftBracket:
                return "[";
            case KeyCode::backslash:
                return "\\";
            case KeyCode::rightBracket:
                return "]";
            case KeyCode::graveAccent:
                return "`";
            case KeyCode::escape:
                return "Esc";
            case KeyCode::enter:
                return "Enter";
            case KeyCode::tab:
                return "Tab";
            case KeyCode::backspace:
                return "Backspace";
            case KeyCode::insert:
                return "Insert";
            case KeyCode::del:
                return "Delete";
            case KeyCode::arrowRight:
                return "Right";
            case KeyCode::arrowLeft:
                return "Left";
            case KeyCode::arrowDown:
                return "Down";
            case KeyCode::arrowUp:
                return "Up";
            case KeyCode::pageUp:
                return "Page Up";
            case KeyCode::pageDown:
                return "Page Down";
            case KeyCode::home:
                return "Home";
            case KeyCode::end:
                return "End";
            case KeyCode::capsLock:
                return "Caps Lock";
            case KeyCode::scrollLock:
                return "Scroll Lock";
            case KeyCode::numLock:
                return "Num Lock";
            case KeyCode::printScreen:
                return "Print Screen";
            case KeyCode::pause:
                return "Pause";
            case KeyCode::leftShift:
                return "Left Shift";
            case KeyCode::leftControl:
                return "Left Ctrl";
            case KeyCode::leftAlt:
                return "Left Alt";
            case KeyCode::leftSuper:
                return "Left Super";
            case KeyCode::rightShift:
                return "Right Shift";
            case KeyCode::rightControl:
                return "Right Ctrl";
            case KeyCode::rightAlt:
                return "Right Alt";
            case KeyCode::rightSuper:
                return "Right Super";
            case KeyCode::menu:
                return "Menu";
            case KeyCode::unknown:
                return "Unknown";
            default:
                return std::format("Key {}", value);
            }
        }

        const char *mouseButtonName(MouseButton button) {
            switch (button) {
            case MouseButton::left:
                return "Left";
            case MouseButton::right:
                return "Right";
            case MouseButton::middle:
                return "Middle";
            case MouseButton::button4:
                return "Mouse 4";
            case MouseButton::button5:
                return "Mouse 5";
            case MouseButton::button6:
                return "Mouse 6";
            case MouseButton::button7:
                return "Mouse 7";
            case MouseButton::button8:
                return "Mouse 8";
            case MouseButton::unknown:
                return "Mouse";
            }
            return "Mouse";
        }

        const char *mouseActionName(MouseButtonAction action) {
            switch (action) {
            case MouseButtonAction::press:
                return "Click";
            case MouseButtonAction::release:
                return "Release";
            case MouseButtonAction::doubleClick:
                return "Double-Click";
            case MouseButtonAction::unknown:
                return "Button";
            }
            return "Button";
        }

        std::string normalize(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            for (const unsigned char ch : text) {
                if (std::isalnum(ch) != 0) {
                    out.push_back(static_cast<char>(std::tolower(ch)));
                }
            }
            return out;
        }

        bool containsNormalized(std::string_view haystack,
                                std::string_view needle) {
            if (needle.empty()) {
                return true;
            }
            return normalize(haystack).find(needle) != std::string::npos;
        }

        BindingView describeSingleTrigger(const ActionTrigger &trigger) {
            BindingView view;
            if (trigger.manualTrigger) {
                view.manual = true;
                return view;
            }

            const auto meta = static_cast<uint8_t>(trigger.metaKey);
            if ((meta & static_cast<uint8_t>(MetaKey::ctrl)) != 0) {
                view.caps.emplace_back("Ctrl");
            }
            if ((meta & static_cast<uint8_t>(MetaKey::shift)) != 0) {
                view.caps.emplace_back("Shift");
            }
            if ((meta & static_cast<uint8_t>(MetaKey::alt)) != 0) {
                view.caps.emplace_back("Alt");
            }

            if (trigger.key.useKeyCode) {
                view.caps.push_back(keyLabel(trigger.key.keyCode));
                switch (trigger.key.keyAction) {
                case KeyAction::release:
                    view.qualifier = "on release";
                    break;
                case KeyAction::hold:
                    view.qualifier = "while held";
                    break;
                case KeyAction::press:
                case KeyAction::unknown:
                    break;
                }
            }

            if (trigger.mouse.useMouseButton) {
                view.caps.push_back(
                    std::format("{} {}",
                                mouseButtonName(trigger.mouse.mouseButton),
                                mouseActionName(trigger.mouse.mouseAction)));
            }

            view.unbound = view.caps.empty();

            std::string summary;
            for (std::size_t i = 0; i < view.caps.size(); ++i) {
                if (i != 0) {
                    summary += " + ";
                }
                summary += view.caps[i];
            }
            if (view.unbound) {
                summary = "Unbound";
            }
            if (!view.qualifier.empty()) {
                summary += ' ';
                summary += view.qualifier;
            }
            view.summary = std::move(summary);
            return view;
        }

        BindingView describeBindings(const std::vector<ActionTrigger> &triggers,
                                     ActionScope scope) {
            if (triggers.empty()) {
                BindingView view;
                view.manual = true;
                view.summary = std::format("Manual · {}", scopeLabel(scope));
                return view;
            }

            BindingView primary = describeSingleTrigger(triggers.front());
            std::string combined = primary.summary;
            for (std::size_t i = 1; i < triggers.size(); ++i) {
                const BindingView extra = describeSingleTrigger(triggers[i]);
                if (!extra.summary.empty()) {
                    combined += " / ";
                    combined += extra.summary;
                }
            }
            if (triggers.size() > 1) {
                const std::string extraTag =
                    std::format("+{}", triggers.size() - 1);
                if (primary.qualifier.empty()) {
                    primary.qualifier = extraTag;
                } else {
                    primary.qualifier += ' ';
                    primary.qualifier += extraTag;
                }
            }
            combined += " · ";
            combined += scopeLabel(scope);
            primary.summary = std::move(combined);
            return primary;
        }

        std::string ellipsize(std::string_view text, float maxWidth) {
            if (text.empty() || maxWidth <= 0.f) {
                return {};
            }

            const ImVec2 full =
                ImGui::CalcTextSize(text.data(), text.data() + text.size());
            if (full.x <= maxWidth) {
                return std::string(text);
            }

            const char *ellipsis = "...";
            const float ellipsisWidth = ImGui::CalcTextSize(ellipsis).x;
            if (ellipsisWidth > maxWidth) {
                return {};
            }

            std::size_t low = 0;
            std::size_t high = text.size();
            while (low < high) {
                const std::size_t mid = (low + high + 1) / 2;
                const float width =
                    ImGui::CalcTextSize(text.data(), text.data() + mid).x;
                if (width + ellipsisWidth <= maxWidth) {
                    low = mid;
                } else {
                    high = mid - 1;
                }
            }

            const auto isContinuation = [](unsigned char ch) {
                return (ch & 0xC0) == 0x80;
            };
            while (low > 0 &&
                   isContinuation(static_cast<unsigned char>(text[low - 1]))) {
                --low;
            }
            if (low > 0 &&
                (static_cast<unsigned char>(text[low - 1]) & 0x80) != 0) {
                --low;
                while (low > 0 && isContinuation(static_cast<unsigned char>(
                                      text[low - 1]))) {
                    --low;
                }
            }

            std::string result(text.substr(0, low));
            result += ellipsis;
            return result;
        }

        float chipWidth(std::string_view text) {
            return ImGui::CalcTextSize(text.data(), text.data() + text.size())
                       .x +
                   (kChipPadX * 2.f);
        }

        float bindingWidth(const BindingView &binding, const char *scope) {
            float width = chipWidth(scope);
            if (binding.manual) {
                return width + chipWidth("Manual") + kScopeGap;
            }
            if (binding.unbound) {
                return width + ImGui::CalcTextSize("Unbound").x + kScopeGap;
            }

            const float plusWidth = ImGui::CalcTextSize("+").x;
            for (std::size_t i = 0; i < binding.caps.size(); ++i) {
                if (i != 0) {
                    width += kChipGap + plusWidth + kChipGap;
                }
                width += chipWidth(binding.caps[i]);
            }
            if (!binding.qualifier.empty()) {
                width += kClusterGap +
                         ImGui::CalcTextSize(binding.qualifier.c_str()).x;
            }
            return width + kScopeGap;
        }

        float drawChip(ImDrawList *drawList,
                       const ImVec2 &pos,
                       std::string_view text,
                       ImU32 background,
                       ImU32 foreground,
                       ImU32 border,
                       bool bordered) {
            const ImVec2 textSize =
                ImGui::CalcTextSize(text.data(), text.data() + text.size());
            const ImVec2 size(textSize.x + (kChipPadX * 2.f),
                              textSize.y + (kChipPadY * 2.f));
            const ImVec2 end(pos.x + size.x, pos.y + size.y);
            drawList->AddRectFilled(pos, end, background, 3.f);
            if (bordered) {
                drawList->AddRect(pos, end, border, 3.f);
            }
            drawList->AddText(ImVec2(pos.x + kChipPadX, pos.y + kChipPadY),
                              foreground,
                              text.data(),
                              text.data() + text.size());
            return size.x;
        }

        void drawBinding(ImDrawList *drawList,
                         float x,
                         float textY,
                         const BindingView &binding,
                         ActionScope scope,
                         const Palette &palette) {
            const float textHeight = ImGui::GetTextLineHeight();
            const float chipY = textY - kChipPadY;
            const char *scopeName = scopeLabel(scope);

            auto advanceText = [&](std::string_view text, ImU32 color) {
                drawList->AddText(ImVec2(x, textY),
                                  color,
                                  text.data(),
                                  text.data() + text.size());
                x += ImGui::CalcTextSize(text.data(), text.data() + text.size())
                         .x;
            };

            if (binding.manual) {
                x += drawChip(drawList,
                              ImVec2(x, chipY),
                              "Manual",
                              palette.manualBackground,
                              palette.text,
                              palette.manualBorder,
                              true);
                x += kScopeGap;
            } else if (binding.unbound) {
                advanceText("Unbound", palette.muted);
                x += kScopeGap;
            } else {
                for (std::size_t i = 0; i < binding.caps.size(); ++i) {
                    if (i != 0) {
                        x += kChipGap;
                        advanceText("+", palette.muted);
                        x += kChipGap;
                    }
                    x += drawChip(drawList,
                                  ImVec2(x, chipY),
                                  binding.caps[i],
                                  palette.keyBackground,
                                  palette.text,
                                  palette.keyBorder,
                                  true);
                }
                if (!binding.qualifier.empty()) {
                    x += kClusterGap;
                    advanceText(binding.qualifier, palette.muted);
                }
                x += kScopeGap;
            }

            drawChip(drawList,
                     ImVec2(x, chipY),
                     scopeName,
                     scopeFillColor(scope),
                     scopeTextColor(scope),
                     0,
                     false);
        }

        void drawActionName(ImDrawList *drawList,
                            const ImVec2 &pos,
                            std::string_view name,
                            const Palette &palette) {
            const auto dot = name.find('.');
            if (dot == std::string_view::npos) {
                drawList->AddText(
                    pos, palette.text, name.data(), name.data() + name.size());
                return;
            }

            const auto prefixEnd = dot + 1;
            drawList->AddText(
                pos, palette.muted, name.data(), name.data() + prefixEnd);
            const float prefixWidth =
                ImGui::CalcTextSize(name.data(), name.data() + prefixEnd).x;
            drawList->AddText(ImVec2(pos.x + prefixWidth, pos.y),
                              palette.text,
                              name.data() + prefixEnd,
                              name.data() + name.size());
        }

        void drawCenteredNote(const char *text) {
            const ImVec2 textSize = ImGui::CalcTextSize(text);
            const ImVec2 available = ImGui::GetContentRegionAvail();
            ImGui::SetCursorPosY(
                ImGui::GetCursorPosY() +
                std::max(0.f, (available.y - textSize.y) * 0.5f));
            if (available.x > textSize.x) {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                                     ((available.x - textSize.x) * 0.5f));
                ImGui::TextDisabled("%s", text);
                return;
            }

            ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + available.x);
            ImGui::TextDisabled("%s", text);
            ImGui::PopTextWrapPos();
        }

        bool scopeButton(const char *label, bool active) {
            const ImGuiStyle &style = ImGui::GetStyle();
            const ImVec4 accent = style.Colors[ImGuiCol_CheckMark];
            ImVec4 button = style.Colors[ImGuiCol_FrameBg];
            ImVec4 hovered = style.Colors[ImGuiCol_FrameBgHovered];
            ImVec4 pressed = style.Colors[ImGuiCol_FrameBgActive];
            ImVec4 text = style.Colors[ImGuiCol_Text];
            if (active) {
                button = ImVec4(accent.x, accent.y, accent.z, 0.90f);
                hovered = ImVec4(std::min(accent.x + 0.08f, 1.f),
                                 std::min(accent.y + 0.08f, 1.f),
                                 std::min(accent.z + 0.08f, 1.f),
                                 1.f);
                pressed = ImVec4(
                    accent.x * 0.85f, accent.y * 0.85f, accent.z * 0.85f, 1.f);
                text = ImVec4(1.f, 1.f, 1.f, 1.f);
            }

            ImGui::PushStyleColor(ImGuiCol_Button, button);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hovered);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pressed);
            ImGui::PushStyleColor(ImGuiCol_Text, text);
            const bool clicked = ImGui::Button(label);
            ImGui::PopStyleColor(4);
            return clicked;
        }

        std::string countLabel(std::size_t shown, std::size_t total) {
            if (shown == total) {
                return std::format(
                    "{} {}", total, total == 1 ? "action" : "actions");
            }
            return std::format("{} of {}", shown, total);
        }

        void drawRightAlignedCount(const std::string &label) {
            const float width = ImGui::CalcTextSize(label.c_str()).x;
            const float minX = ImGui::GetWindowContentRegionMin().x;
            const float target =
                std::max(minX, ImGui::GetWindowContentRegionMax().x - width);
            if (ImGui::GetCursorPosX() + 8.f < target) {
                ImGui::SameLine(target);
            } else {
                ImGui::NewLine();
                ImGui::SetCursorPosX(target);
            }
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", label.c_str());
        }

        void drawToolbar(char *filter,
                         std::size_t filterSize,
                         uint8_t &scopeFilter,
                         std::size_t shown,
                         std::size_t total) {
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputTextWithHint("##ActionFilter",
                                     "Filter by name, description, or shortcut",
                                     filter,
                                     filterSize);

            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Scope");

            constexpr std::pair<ScopeFilter, const char *> options[] = {
                {ScopeFilter::all, "All"},
                {ScopeFilter::app, "App"},
                {ScopeFilter::project, "Project"},
                {ScopeFilter::scene, "Scene"},
            };
            for (const auto &[filterValue, label] : options) {
                ImGui::SameLine();
                if (scopeButton(label,
                                scopeFilter ==
                                    static_cast<uint8_t>(filterValue))) {
                    scopeFilter = static_cast<uint8_t>(filterValue);
                }
            }

            drawRightAlignedCount(countLabel(shown, total));
        }

        void drawColumnHeader() {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + kRowPadX);
            ImGui::TextDisabled("ACTION");

            const char *binding = "BINDING";
            const float width = ImGui::CalcTextSize(binding).x;
            const float minX = ImGui::GetWindowContentRegionMin().x;
            const float target = std::max(
                minX, ImGui::GetWindowContentRegionMax().x - width - kRowPadX);
            ImGui::SameLine(target);
            ImGui::TextDisabled("%s", binding);
        }

        void drawScopeHeader(ActionScope scope) {
            const float textHeight = ImGui::GetTextLineHeight();
            const float height = textHeight + 12.f;
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
            ImGui::Dummy(ImVec2(width, height));

            const char *label = scopeLabel(scope);
            const ImVec2 textSize = ImGui::CalcTextSize(label);
            const float textY = origin.y + ((height - textHeight) * 0.5f);
            const float textX = origin.x + 2.f;
            ImDrawList *drawList = ImGui::GetWindowDrawList();
            drawList->AddText(
                ImVec2(textX, textY), scopeTextColor(scope), label);

            const float lineStart = textX + textSize.x + 10.f;
            const float lineY = textY + (textHeight * 0.5f);
            if (lineStart < origin.x + width) {
                drawList->AddLine(ImVec2(lineStart, lineY),
                                  ImVec2(origin.x + width, lineY),
                                  ImGui::GetColorU32(ImGuiCol_Separator));
            }
        }

        void drawTooltip(const ActionRow &row) {
            if (!ImGui::BeginItemTooltip()) {
                return;
            }

            ImGui::TextUnformatted(row.action->name.c_str());
            if (!row.action->description.empty()) {
                ImGui::PushStyleColor(
                    ImGuiCol_Text,
                    ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + 360.f);
                ImGui::TextUnformatted(row.action->description.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            ImGui::Separator();
            ImGui::TextUnformatted(row.binding.summary.c_str());
            ImGui::EndTooltip();
        }

        void drawActionRow(const ActionRow &row, const Palette &palette) {
            const ActionDesc &action = *row.action;
            const float textHeight = ImGui::GetTextLineHeight();
            const float chipHeight = textHeight + (kChipPadY * 2.f);
            const bool hasDescription = !action.description.empty();
            const float contentHeight =
                hasDescription ? (textHeight * 2.f) + 3.f : chipHeight;
            const float rowHeight = (kRowPadY * 2.f) + contentHeight;
            const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
            const ImVec2 origin = ImGui::GetCursorScreenPos();

            ImGui::PushID(action.name.c_str());
            ImGui::InvisibleButton("##row", ImVec2(width, rowHeight));
            const bool hovered = ImGui::IsItemHovered();
            drawTooltip(row);
            ImGui::PopID();

            ImDrawList *drawList = ImGui::GetWindowDrawList();
            const ImVec2 rowEnd(origin.x + width, origin.y + rowHeight);
            drawList->PushClipRect(origin, rowEnd, true);

            if (hovered) {
                drawList->AddRectFilled(origin, rowEnd, palette.hover);
            }

            const float accentInset = 6.f;
            drawList->AddRectFilled(ImVec2(origin.x, origin.y + accentInset),
                                    ImVec2(origin.x + kAccentWidth,
                                           origin.y + rowHeight - accentInset),
                                    scopeTextColor(action.scope),
                                    2.f);
            drawList->AddLine(ImVec2(origin.x, rowEnd.y - 1.f),
                              ImVec2(rowEnd.x, rowEnd.y - 1.f),
                              palette.separator);

            const float clusterWidth =
                bindingWidth(row.binding, scopeLabel(action.scope));
            const float clusterX = std::max(origin.x + kRowPadX,
                                            rowEnd.x - kRowPadX - clusterWidth);
            const float textX = origin.x + kRowPadX;
            const float textWidth = std::max(0.f, clusterX - 16.f - textX);
            const float nameY =
                hasDescription ? origin.y + kRowPadY
                               : origin.y + ((rowHeight - textHeight) * 0.5f);
            const float clusterTextY =
                origin.y + ((rowHeight - textHeight) * 0.5f);

            drawList->PushClipRect(
                ImVec2(textX, origin.y),
                ImVec2(std::max(textX, clusterX - 16.f), rowEnd.y),
                true);
            const std::string shownName = ellipsize(action.name, textWidth);
            if (!shownName.empty()) {
                drawActionName(
                    drawList, ImVec2(textX, nameY), shownName, palette);
            }
            if (hasDescription) {
                const std::string shownDescription =
                    ellipsize(action.description, textWidth);
                if (!shownDescription.empty()) {
                    drawList->AddText(ImVec2(textX, nameY + textHeight + 3.f),
                                      palette.muted,
                                      shownDescription.c_str());
                }
            }
            drawList->PopClipRect();

            drawBinding(drawList,
                        clusterX,
                        clusterTextY,
                        row.binding,
                        action.scope,
                        palette);
            drawList->PopClipRect();
        }

        std::vector<ActionRow>
        collectRows(const Core::ActionSystem::ActionSubSystem &subsystem,
                    std::string_view filter,
                    uint8_t scopeFilter) {
            const std::string needle = normalize(filter);
            std::vector<ActionRow> rows;
            rows.reserve(subsystem.getActions().size());

            for (const auto &entry : subsystem.getActions()) {
                const ActionDesc &action = entry.second;
                if (scopeFilter == static_cast<uint8_t>(ScopeFilter::app) &&
                    action.scope != ActionScope::app) {
                    continue;
                }
                if (scopeFilter == static_cast<uint8_t>(ScopeFilter::project) &&
                    action.scope != ActionScope::project) {
                    continue;
                }
                if (scopeFilter == static_cast<uint8_t>(ScopeFilter::scene) &&
                    action.scope != ActionScope::scene) {
                    continue;
                }

                BindingView binding = describeBindings(
                    subsystem.getTriggers(action.name), action.scope);
                if (!needle.empty() &&
                    !containsNormalized(action.name, needle) &&
                    !containsNormalized(action.description, needle) &&
                    !containsNormalized(binding.summary, needle)) {
                    continue;
                }

                rows.push_back(ActionRow{.action = &action,
                                         .binding = std::move(binding)});
            }

            std::ranges::sort(rows,
                              [](const ActionRow &lhs, const ActionRow &rhs) {
                                  const auto lhsScope =
                                      static_cast<uint8_t>(lhs.action->scope);
                                  const auto rhsScope =
                                      static_cast<uint8_t>(rhs.action->scope);
                                  if (lhsScope != rhsScope) {
                                      return lhsScope < rhsScope;
                                  }
                                  return lhs.action->name < rhs.action->name;
                              });
            return rows;
        }

        void drawList(const std::vector<ActionRow> &rows,
                      bool grouped,
                      const char *emptyMessage) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg,
                                  ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, 0.f));
            ImGui::BeginChild("##ActionList",
                              ImVec2(0.f, 0.f),
                              ImGuiChildFlags_None,
                              ImGuiWindowFlags_None);

            if (rows.empty()) {
                drawCenteredNote(emptyMessage);
            } else {
                const Palette palette = makePalette();
                bool hasGroup = false;
                ActionScope current = ActionScope::app;
                for (const ActionRow &row : rows) {
                    if (grouped &&
                        (!hasGroup || current != row.action->scope)) {
                        if (hasGroup) {
                            ImGui::Dummy(ImVec2(1.f, 8.f));
                        }
                        drawScopeHeader(row.action->scope);
                        current = row.action->scope;
                        hasGroup = true;
                    }
                    drawActionRow(row, palette);
                }
            }

            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }
    } // namespace

    static constexpr auto windowName =
        Common::Helpers::concat(Icons::CodIcons::KEYBOARD, "  Actions");

    ActionsPanel::ActionsPanel() : Panel(std::string(windowName.data())) {
        m_visible = true;
    }

    void ActionsPanel::onDraw() {
        const auto subsystem =
            GAppContext::getInstance()
                .getSubSystem<Core::ActionSystem::ActionSubSystem>();
        if (!subsystem) {
            drawCenteredNote("Action system is not available.");
            return;
        }

        const std::vector<ActionRow> rows =
            collectRows(*subsystem, m_filter, m_scopeFilter);
        const std::size_t total = subsystem->getActions().size();
        drawToolbar(
            m_filter, sizeof(m_filter), m_scopeFilter, rows.size(), total);
        ImGui::Spacing();
        drawColumnHeader();
        ImGui::Separator();

        const char *emptyMessage = total == 0 ? "No actions are registered."
                                              : "No actions match this filter.";
        drawList(rows,
                 m_scopeFilter == static_cast<uint8_t>(ScopeFilter::all),
                 emptyMessage);
    }
} // namespace Bess::UI

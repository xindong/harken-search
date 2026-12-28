// Settings > Plugins, included by SettingsDialog.inl: one card for every plugin. It unfolds to the
// plugin's own settings, to who made it and to the way to get rid of it.
{
#if defined(__APPLE__)
    ImVec4 dawCardFill=ImLerp(preview.dialogBG,preview.interfaceText,.06f);
#include "SettingsCardDisclosure.inl"
#endif
    auto& host=g_plugins->host;
    const char* language=PluginLanguage();
    const auto& style=ImGui::GetStyle();
    std::string toggle,open,retry; bool pickPackage=false;

    // From edge to edge of what is in the card.
    const auto rule=[&](float left,float right) {
        const auto at=ImGui::GetCursorScreenPos();
        const float x=at.x-ImGui::GetCursorPosX();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(x+left,at.y),ImVec2(x+right,at.y),ImGui::GetColorU32(dawCardRule));
        ImGui::Dummy(ImVec2(0,1.f));
    };
    // Minus, a number to type over, plus; next to it what can be chosen instead of a number.
    const auto number=[&](const hp::SettingField& field,const std::string& key,std::string& value,float width) {
        const auto* instead=field.options.empty() ? nullptr : &field.options.front();
        const bool other=instead && value==instead->value;
        auto& typed=editor.pluginNumbers[key];
        if (typed.empty()) typed=other ? field.fallback : value;
        const auto set=[&](int now) {typed=value=std::to_string(std::clamp(now,field.low,field.high));};
        const int now=hp::ParseNumber(typed).value_or(field.low);

        const float height=ImGui::GetFrameHeight(),stroke=aura::ui::dpi::Px(1.4f),arm=ImGui::GetFontSize()*.3f,rounding=style.FrameRounding;
        const ImVec2 toggle=instead ? aura::ui::FittedActionButtonSize(instead->label.In(language).c_str(),ImVec2(0,height)) : ImVec2();
        const float gap=field.unit.empty() ? 0.f : ImGui::GetFontSize()*.25f,unit=ImGui::CalcTextSize(field.unit.c_str()).x;
        const float beside=width-toggle.x-style.ItemInnerSpacing.x;
        const bool below=instead && beside<2.f*height+ImGui::CalcTextSize("000000").x+gap+unit; // not enough room next to it
        const float all=instead && !below ? beside : width,middle=std::max(1.f,all-2.f*height);
        const ImVec2 from=ImGui::GetCursorScreenPos(),to(from.x+all,from.y+height);
        auto* draw=ImGui::GetWindowDrawList();
        const auto line=ImGui::GetColorU32(ImGuiCol_Border);
        const float shade=other ? .4f : 1.f; // not in use
        draw->AddRectFilled(from,to,ImGui::GetColorU32(ImGuiCol_FrameBg),rounding);
        const auto step=[&](const char* id,float x,int by) {
            ImGui::SetCursorScreenPos(ImVec2(x,from.y));
            ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat,true);
            if (ImGui::InvisibleButton(id,ImVec2(height,height),ImGuiButtonFlags_EnableNav)) set(now+by);
            ImGui::PopItemFlag();
            su::Observe((key+id).c_str());
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused())
                draw->AddRectFilled(ImVec2(x,from.y),ImVec2(x+height,to.y),ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_FrameBgActive : ImGuiCol_FrameBgHovered),
                                    rounding,by<0 ? ImDrawFlags_RoundCornersLeft : ImDrawFlags_RoundCornersRight);
            const bool end=by<0 ? now<=field.low : now>=field.high;
            const ImVec2 at(x+height*.5f,from.y+height*.5f);
            const auto ink=ImGui::GetColorU32(ImGuiCol_Text,end ? .4f : shade);
            draw->AddLine(ImVec2(at.x-arm,at.y),ImVec2(at.x+arm,at.y),ink,stroke);
            if (by>0) draw->AddLine(ImVec2(at.x,at.y-arm),ImVec2(at.x,at.y+arm),ink,stroke);
        };
        step("-less",from.x,-field.step);
        step("-more",to.x-height,field.step);
        draw->AddLine(ImVec2(from.x+height,from.y),ImVec2(from.x+height,to.y),line);
        draw->AddLine(ImVec2(to.x-height,from.y),ImVec2(to.x-height,to.y),line);

        // The number stands in the middle together with its unit.
        char text[16]{};
        std::snprintf(text,sizeof(text),"%s",typed.c_str());
        const float digits=ImGui::CalcTextSize(text).x;
        const float pad=std::max(style.FramePadding.x*.5f,(middle-digits-gap-unit)*.5f);
        ImGui::SetCursorScreenPos(ImVec2(from.x+height,from.y));
        ImGui::SetNextItemWidth(middle);
        ImGui::PushStyleColor(ImGuiCol_FrameBg,ImVec4());
        ImGui::PushStyleColor(ImGuiCol_Text,ImGui::GetColorU32(ImGuiCol_Text,shade));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2(pad,style.FramePadding.y));
        const bool edited=ImGui::InputText("##number",text,std::min<std::size_t>(sizeof(text),8),
            ImGuiInputTextFlags_AutoSelectAll|ImGuiInputTextFlags_CallbackCharFilter,
            [](ImGuiInputTextCallbackData* data) {return data->EventChar<'0' || data->EventChar>'9' ? 1 : 0;});
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        su::Observe((key+"-number").c_str());
        draw->AddText(ImVec2(from.x+height+pad+digits+gap,from.y+style.FramePadding.y),ImGui::GetColorU32(ImGuiCol_TextDisabled,shade),field.unit.c_str());
        if (edited) {
            typed=text;
            if (const auto entered=hp::ParseNumber(typed); entered && *entered>=field.low && *entered<=field.high) value=typed;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) set(hp::ParseNumber(typed).value_or(now));
        else if (!ImGui::IsItemActive() && !other) typed=value;
        draw->AddRect(from,to,line,rounding);
        if (!instead) return;
        ImGui::SetCursorScreenPos(below ? ImVec2(from.x,to.y+style.ItemSpacing.y) : ImVec2(to.x+style.ItemInnerSpacing.x,from.y));
        if (aura::ui::ActionButton(instead->label.In(language).c_str(),toggle,other ? aura::ui::ButtonVariant::PrimarySearch : aura::ui::ButtonVariant::Secondary)) {
            if (other) set(now);
            else value=instead->value;
        }
        su::Observe((key+"-instead").c_str());
    };
    const auto settings=[&](hp::Plugin& plugin,float left,float right) {
        const float controlW=std::min(aura::ui::dpi::Px(270.f),(right-left)*.44f),controlX=right-controlW;
        std::string group;
        for (const auto& field:plugin.manifest.settings) {
            if (const auto& name=field.group.In(language); !name.empty() && name!=group) {
                if (!group.empty()) rule(left,right);
                group=name;
                ImGui::SetCursorPosX(left);
                ImGui::PushFont(GetUIFontEmphasis(),settingsBodyPx);
                ImGui::TextUnformatted(group.c_str());
                ImGui::PopFont();
            }
            const std::string key="plugin."+plugin.id+"."+field.key;
            const std::string saved=host.Value(plugin,field.key);
            const auto edit=editor.pluginEdits.find(key);
            std::string value=edit==editor.pluginEdits.end() ? saved : edit->second;
            const std::string before=value;

            ImGui::PushID(field.key.c_str());
            const bool listed=field.kind==hp::SettingKind::Choice || field.kind==hp::SettingKind::Dynamic;
            // Asking a plugin for its choices may be slow (sound devices), so once per look.
            auto* options=listed ? &editor.pluginOptions[key] : nullptr;
            if (options && options->empty()) *options=host.Options(plugin,field);
            const auto chosen=[&]() -> std::string {
                const auto current=std::find_if(options->begin(),options->end(),[&](const auto& option){return option.first==value;});
                return current==options->end() ? value : current->second;
            };
            // A choice that is too long takes the room its label leaves.
            float width=controlW;
            if (listed) {
                const float needed=std::ceil(ImGui::CalcTextSize(chosen().c_str()).x+style.FramePadding.x+ImGui::GetFrameHeight())+1.f;
                const float free=right-left-ImGui::CalcTextSize(field.label.In(language).c_str()).x-style.ItemSpacing.x;
                if (needed>width && free>width) width=std::min(needed,std::floor(free));
            }
            const float fieldX=right-width;
            const float rowY=ImGui::GetCursorPosY();
            ImGui::SetCursorPosX(left);
            ImGui::AlignTextToFramePadding();
            ImGui::PushTextWrapPos(fieldX-style.ItemSpacing.x);
            ImGui::TextUnformatted(field.label.In(language).c_str());
            ImGui::PopTextWrapPos();
            const float labelBottom=ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(fieldX,rowY));
            ImGui::SetNextItemWidth(width);
            ImGui::BeginGroup();
            if (listed) {
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(12,8));
                if (ImGui::BeginCombo("##value","",ImGuiComboFlags_HeightLarge)) {
                    if (ImGui::IsWindowAppearing()) *options=host.Options(plugin,field);
                    for (const auto& [choice,label]:*options) {
                        ImGui::PushID(choice.c_str());
                        if (ImGui::Selectable(label.c_str(),choice==value)) value=choice;
                        su::Observe(("option-"+choice).c_str());
                        ImGui::PopID();
                    }
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
                    ImGui::EndCombo();
                }
                // Looked up last: opening the list has just replaced the choices.
                centeredComboText(chosen().c_str());
                ImGui::PopStyleVar();
            } else if (field.kind==hp::SettingKind::Number) {
                number(field,key,value,controlW);
            } else if (field.kind==hp::SettingKind::Folder) {
                stringInput(value);
                if (ImGui::CalcTextSize(value.c_str()).x>ImGui::GetItemRectSize().x-2.f*style.FramePadding.x &&
                    ImGui::IsItemHovered() && !ImGui::IsItemActive()) fullTextTooltip(value.c_str());
                if (aura::ui::SmallActionButton(L(Browse)))
                    if (const auto folder=OpenFolderDialog(g_hwnd); !folder.empty()) value=folder;
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::PushTextWrapPos(right);
                ImGui::TextUnformatted(host.Info(plugin,field).c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndGroup();
            su::Observe(("plugin-"+field.key).c_str());
            if (editor.focusId==key) {ImGui::SetScrollHereY(.25f);editor.focusId.clear();}
            if (value!=before) {
                if (value==saved) editor.pluginEdits.erase(key);
                else editor.pluginEdits[key]=value;
            }
            ImGui::SetCursorPosY(std::max(labelBottom,ImGui::GetCursorPosY()));
            ImGui::PopID();
        }
    };
    const auto card=[&](const hp::Plugin& plugin) {
        ImGui::PushID(plugin.id.c_str());
        const float frame=ImGui::GetFrameHeight();
        const ImVec2 padding(ImGui::GetFontSize()*.72f,ImGui::GetFontSize()*.40f),origin=ImGui::GetCursorPos();
        const float reserve=std::max(0.f,style.ScrollbarSize-ImGui::GetCurrentWindowRead()->ScrollbarSizes.x);
        const float cardRight=origin.x+ImGui::GetContentRegionAvail().x-reserve;
        const float left=origin.x+padding.x,right=cardRight-padding.x,top=origin.y+padding.y;
        const bool unfolded=editor.plugin==plugin.id;
        const bool working=plugin.problem==hp::Problem::None;
        const auto name=plugin.manifest.name.In(language).empty() ? plugin.id : plugin.manifest.name.In(language);
        const auto status=PluginProblemText(&plugin,plugin.manifest,plugin.problem);
        const char* more=PluginHasSettings(plugin) ? L(Menu_Settings) : L(Plugins_Details);
        const char* next=plugin.problem==hp::Problem::Crashed || plugin.problem==hp::Problem::WouldNotStart ? L(Plugins_Retry)
                       : plugin.problem==hp::Problem::NeedsHarken ? L(Plugins_UpdateHarken)
                       : PluginDamaged(plugin.problem) ? L(Plugins_Reinstall)
                       : plugin.Running() && plugin.manifest.panel ? L(Plugins_Open) : nullptr;

        auto* draw=ImGui::GetWindowDrawList();
        ImDrawListSplitter layers;
        layers.Split(draw,2);
        layers.SetCurrentChannel(draw,1);
        ImGui::BeginGroup();
        // From the right: what unfolds, the switch, one button. Name, version and status get the
        // rest and move below when there is not enough of it.
        float x=right;
        const float moreW=ImGui::CalcTextSize(more).x+disclosureGlyph+disclosurePad*3.f;
        x-=moreW;
        ImGui::SetCursorPos(ImVec2(x,top));
        if (drawDawDisclosure(more,ImVec2(moreW,frame),unfolded,true,false,"plugin-more")) {
            editor.plugin=unfolded ? std::string{} : plugin.id;
            editor.pluginOptions.clear();
        }
        if (working) {
            x-=style.ItemSpacing.x+44.f;
            ImGui::SetCursorPos(ImVec2(x,top+(frame-24.f)*.5f));
            bool on=plugin.enabled && !plugin.Stopping();
            const bool wasOn=on;
            transportSwitch(on,44.f);
            su::Observe("plugin-switch");
            if (on!=wasOn) toggle=plugin.id;
        }
        if (next) {
            const auto size=aura::ui::FittedActionButtonSize(next,ImVec2(0,frame));
            x-=style.ItemSpacing.x+size.x;
            ImGui::SetCursorPos(ImVec2(x,top));
            if (aura::ui::ActionButton(next,size)) {
                // Updating closes Settings, so what is unsaved is asked about first.
                if (plugin.problem==hp::Problem::NeedsHarken) requestAction("update-harken");
                else if (PluginDamaged(plugin.problem)) pickPackage=true;
                else (next==L(Plugins_Open) ? open : retry)=plugin.id;
            }
            su::Observe("plugin-next");
        }
        const float textRight=x-style.ItemSpacing.x;
        ImGui::SetCursorPos(ImVec2(left,top));
        ImGui::AlignTextToFramePadding();
        ImGui::PushTextWrapPos(std::max(left+1.f,textRight));
        ImGui::PushFont(GetUIFontEmphasis(),settingsBodyPx);
        ImGui::TextUnformatted(name.c_str());
        ImGui::PopFont();
        su::Observe("plugin-name");
        if (editor.focusId=="plugin."+plugin.id) {ImGui::SetScrollHereY(.25f);editor.focusId.clear();}
        const auto version=plugin.manifest.version.Text();
        if (ImGui::GetItemRectMax().x+style.ItemSpacing.x+ImGui::CalcTextSize(version.c_str()).x<=ImGui::GetWindowPos().x-ImGui::GetScrollX()+textRight)
            ImGui::SameLine();
        else ImGui::SetCursorPosX(left);
        ImGui::TextDisabled("%s",version.c_str());
        ImGui::PopTextWrapPos();
        if (!status.empty()) {
            ImGui::SetCursorPosX(left);
            ImGui::PushTextWrapPos(right);
            ImGui::TextUnformatted(status.c_str());
            ImGui::PopTextWrapPos();
            su::Observe("plugin-status");
        }
        if (unfolded) {
            rule(left,right);
            if (PluginHasSettings(plugin)) {
                settings(*host.Find(plugin.id),left,right);
                rule(left,right);
            }
            ImGui::SetCursorPosX(left);
            PluginFacts({{L(Plugins_Author),plugin.manifest.author},{L(Plugins_Publisher),PluginPublisher()},
                         {L(Plugins_Uses),PluginUses(plugin.manifest)}},right);
            ImGui::SetCursorPosX(left);
            if (aura::ui::ActionButton(L(Plugins_Remove))) editor.pluginRemoval=plugin.id;
            su::Observe("plugin-remove");
        }
        ImGui::EndGroup();
        const float bottom=std::max(ImGui::GetCursorPosY()-style.ItemSpacing.y,top+frame)+padding.y;
        const ImVec2 windowOffset(ImGui::GetWindowPos().x-ImGui::GetScrollX(),ImGui::GetWindowPos().y-ImGui::GetScrollY());
        layers.SetCurrentChannel(draw,0);
        draw->AddRectFilled(ImVec2(windowOffset.x+origin.x,windowOffset.y+origin.y),
            ImVec2(windowOffset.x+cardRight,windowOffset.y+bottom),ImGui::GetColorU32(dawCardFill),8.f);
        layers.Merge(draw);
        ImGui::SetCursorPos(ImVec2(origin.x,bottom));
        ImGui::Dummy(ImVec2(0,0));
        ImGui::PopID();
    };
    if (!host.Plugins().empty()) {
        heading(L(Plugins_Installed));
        for (const auto& plugin:host.Plugins()) card(plugin);
        ImGui::Dummy(ImVec2(0,12));
    }
    const float rowX=ImGui::GetCursorPosX(),rowW=ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped("%s",L(Plugins_Package));
    const auto installCaption=WrapButtonLabel(L(Plugins_FromFile),rowW-2.f);
    const auto size=aura::ui::FittedActionButtonSize(installCaption.c_str());
    const float buttonX=rowX+std::max(0.f,rowW-size.x);
    if(rowX+ImGui::CalcTextSize(L(Plugins_Package)).x+ImGui::GetStyle().ItemSpacing.x<=buttonX)
        ImGui::SameLine(buttonX);
    else
        ImGui::SetCursorPosX(buttonX);
    const bool fromFile=aura::ui::ActionButton(installCaption.c_str(),size);
    su::Observe("plugin-from-file");
    if (fromFile || pickPackage) {
        const auto file=Platform::OpenFileDialog(g_hwnd,L(Plugins_FromFile),
            std::string(L(Plugins_PackageFilter))+"|*"+std::string(hp::kPackageExtension));
        if (!file.empty()) state.pluginPackages.push_back(file);
    }

    if (auto* plugin=host.Find(toggle)) host.SetEnabled(*plugin,!plugin->enabled || plugin->Stopping());
    if (auto* plugin=host.Find(retry)) host.SetEnabled(*plugin,true);
    if (!open.empty()) {
        OpenPluginPanel(state,open);
        requestClose();
    }
    if (auto* plugin=host.Find(editor.pluginRemoval)) {
        char title[256];
        std::snprintf(title,sizeof(title),L(Plugins_RemoveTitleFmt),plugin->manifest.name.In(language).c_str());
        if (g_pluginQuestion.Begin("###plugin-removal",title)) {
            ImGui::TextUnformatted(L(Plugins_RemoveText));
            const int answer=g_pluginQuestion.End({L(Cancel),L(Plugins_Remove)},true);
            if (answer==2) host.Remove(*plugin);
            if (answer) editor.pluginRemoval.clear();
        }
    }
}

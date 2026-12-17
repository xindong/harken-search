// Settings > Plugins, included by SettingsDialog.inl: what is installed, and one page for every
// running plugin that has settings of its own.
{
    auto& host=g_plugins->host;
    const char* language=PluginLanguage();
    auto* shown=editor.plugin.empty() ? nullptr : host.Find(editor.plugin);
    if (shown && PluginHasPage(*shown)) {
        std::string group;
        for (const auto& field:shown->manifest.settings) {
            if (const auto& name=field.group.In(language); !name.empty() && name!=group) {
                if (!group.empty()) ImGui::Dummy(ImVec2(0,12));
                group=name;
                heading(group.c_str());
            }
            const std::string key="plugin."+shown->id+"."+field.key;
            const std::string saved=host.Value(*shown,field.key);
            const auto edit=editor.pluginEdits.find(key);
            std::string value=edit==editor.pluginEdits.end() ? saved : edit->second;
            const std::string before=value;

            ImGui::PushID(field.key.c_str());
            const float rowX=ImGui::GetCursorPosX(),rowY=ImGui::GetCursorPosY(),rowW=ImGui::GetContentRegionAvail().x;
            const float controlW=std::min(aura::ui::dpi::Px(270.f),rowW*.44f),controlX=rowX+rowW-controlW;
            ImGui::AlignTextToFramePadding();
            ImGui::PushTextWrapPos(controlX-20);
            ImGui::TextUnformatted(field.label.In(language).c_str());
            ImGui::PopTextWrapPos();
            const float labelBottom=ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(controlX,rowY));
            ImGui::SetNextItemWidth(controlW-2);
            ImGui::BeginGroup();
            if (field.kind==hp::SettingKind::Choice || field.kind==hp::SettingKind::Dynamic) {
                // Asking a plugin for its choices may be slow (sound devices), so once per look.
                auto& options=editor.pluginOptions[key];
                if (options.empty()) options=host.Options(*shown,field);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(12,8));
                if (ImGui::BeginCombo("##value","",ImGuiComboFlags_HeightLarge)) {
                    if (ImGui::IsWindowAppearing()) options=host.Options(*shown,field);
                    for (const auto& [choice,label]:options) {
                        ImGui::PushID(choice.c_str());
                        if (ImGui::Selectable(label.c_str(),choice==value)) value=choice;
                        su::Observe(("option-"+choice).c_str());
                        ImGui::PopID();
                    }
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
                    ImGui::EndCombo();
                }
                // Looked up last: opening the list has just replaced the choices.
                const auto current=std::find_if(options.begin(),options.end(),[&](const auto& option){return option.first==value;});
                centeredComboText(current==options.end() ? value.c_str() : current->second.c_str());
                ImGui::PopStyleVar();
            } else if (field.kind==hp::SettingKind::Folder) {
                stringInput(value);
                if (aura::ui::SmallActionButton(L(Browse)))
                    if (const auto folder=OpenFolderDialog(g_hwnd); !folder.empty()) value=folder;
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::PushTextWrapPos(rowX+rowW-2);
                ImGui::TextUnformatted(host.Info(*shown,field).c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndGroup();
            su::Observe(("plugin-"+field.key).c_str());
            if (value!=before) {
                if (value==saved) editor.pluginEdits.erase(key);
                else editor.pluginEdits[key]=value;
            }
            ImGui::SetCursorPos(ImVec2(rowX,std::max({rowY+42.f,labelBottom,ImGui::GetCursorPosY()})));
            ImGui::Separator();
            ImGui::PopID();
        }
    } else {
        editor.plugin.clear();
        std::string toggle,open,retry;
        const auto card=[&](const hp::Plugin& plugin) {
            ImGui::PushID(plugin.id.c_str());
            const auto& style=ImGui::GetStyle();
            const float frame=ImGui::GetFrameHeight();
            const ImVec2 padding(ImGui::GetFontSize()*.72f,ImGui::GetFontSize()*.40f),origin=ImGui::GetCursorPos();
            const float reserve=std::max(0.f,style.ScrollbarSize-ImGui::GetCurrentWindowRead()->ScrollbarSizes.x);
            const float cardRight=origin.x+ImGui::GetContentRegionAvail().x-reserve;
            const float left=origin.x+padding.x,right=cardRight-padding.x,top=origin.y+padding.y;
            const bool details=editor.pluginDetails==plugin.id;
            const bool working=plugin.problem==hp::Problem::None;
            const auto name=plugin.manifest.name.In(language).empty() ? plugin.id : plugin.manifest.name.In(language);
            const auto status=PluginProblemText(&plugin,plugin.manifest,plugin.problem);
            const char* next=plugin.problem==hp::Problem::Crashed || plugin.problem==hp::Problem::WouldNotStart ? L(Plugins_Retry)
                           : plugin.problem==hp::Problem::NeedsHarken ? L(Plugins_UpdateHarken)
                           : plugin.Running() && plugin.manifest.panel ? L(Plugins_Open) : nullptr;

            auto* draw=ImGui::GetWindowDrawList();
            ImDrawListSplitter layers;
            layers.Split(draw,2);
            layers.SetCurrentChannel(draw,1);
            ImGui::BeginGroup();
            // From the right: details, switch, one button. Name, version and status get the rest
            // and move below when there is not enough of it.
            float x=right;
            const float detailsW=ImGui::CalcTextSize(L(Plugins_Details)).x+disclosureGlyph+disclosurePad*3.f;
            x-=detailsW;
            ImGui::SetCursorPos(ImVec2(x,top));
            if (drawDawDisclosure(L(Plugins_Details),ImVec2(detailsW,frame),details,true,true,"plugin-details"))
                editor.pluginDetails=details ? std::string{} : plugin.id;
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
                if (aura::ui::ActionButton(next,size)) (next==L(Plugins_Open) ? open : next==L(Plugins_Retry) ? retry : editor.action)=
                    plugin.problem==hp::Problem::NeedsHarken ? std::string("update-harken") : plugin.id;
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
            if (details) {
                ImGui::Dummy(ImVec2(0,padding.y));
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
        ImGui::TextUnformatted(L(Plugins_Package));
        const auto size=aura::ui::FittedActionButtonSize(L(Plugins_FromFile));
        ImGui::SameLine(rowX+rowW-size.x);
        if (aura::ui::ActionButton(L(Plugins_FromFile),size)) {
            const auto file=Platform::OpenFileDialog(g_hwnd,L(Plugins_FromFile),
                std::string(L(Plugins_PackageFilter))+"|*"+std::string(hp::kPackageExtension));
            if (!file.empty()) state.pluginPackages.push_back(file);
        }
        su::Observe("plugin-from-file");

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
}

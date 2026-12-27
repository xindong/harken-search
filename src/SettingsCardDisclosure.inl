// Card colors and disclosure control shared by plugin and device settings.
dawCardFill.w=1.f;
const ImVec4 dawCardRule=ImLerp(dawCardFill,preview.interfaceText,.15f);
const ImVec4 dawSecondaryText=ImLerp(preview.interfaceText,dawCardFill,.25f);
const ImVec4 dawInactiveText=ImLerp(dawSecondaryText,dawCardFill,.18f);
const float disclosurePad=ImGui::GetStyle().ItemInnerSpacing.x;
const float disclosureGlyph=ImGui::GetFontSize()*.55f;
auto drawDawDisclosure=[&](const char* label,ImVec2 size,bool open,bool enabled,bool secondary=false,
                          const char* observationId=nullptr) {
    ImGui::PushStyleColor(ImGuiCol_NavCursor,preview.interfaceText);
    ImGui::BeginDisabled(!enabled);
    const bool pressed=ImGui::InvisibleButton(label,size,ImGuiButtonFlags_EnableNav);
    if (observationId) su::Observe(observationId);
    const bool hovered=enabled && ImGui::IsItemHovered();
    const bool held=enabled && ImGui::IsItemActive();
    ImGui::EndDisabled();
    ImGui::PopStyleColor();
    if (!ImGui::IsItemVisible()) return pressed;

    auto* draw=ImGui::GetWindowDrawList();
    const auto boundsMin=ImGui::GetItemRectMin(), boundsMax=ImGui::GetItemRectMax();
    if (hovered || held) {
        const auto fill=ImLerp(dawCardFill,preview.interfaceText,held ? .17f : .10f);
        draw->AddRectFilled(boundsMin,boundsMax,ImGui::GetColorU32(fill),ImGui::GetStyle().FrameRounding);
    }
    const ImVec4 labelColor=!enabled ? dawInactiveText : (secondary ? dawSecondaryText : preview.interfaceText);
    const ImU32 ink=ImGui::GetColorU32(labelColor);
    const ImVec2 center(boundsMax.x-disclosurePad-disclosureGlyph*.5f,(boundsMin.y+boundsMax.y)*.5f);
    const float span=disclosureGlyph*.4f, depth=disclosureGlyph*.22f;
    const ImVec2 labelMin(boundsMin.x+disclosurePad,center.y-ImGui::GetTextLineHeight()*.5f);
    const float labelRight=boundsMax.x-disclosureGlyph-disclosurePad*2.f;
    ImGui::PushStyleColor(ImGuiCol_Text,labelColor);
    ImGui::RenderTextEllipsis(draw,labelMin,{labelRight,boundsMax.y},labelRight,label,nullptr,nullptr);
    ImGui::PopStyleColor();
    const bool down=enabled && (open!=pressed);
    const ImVec2 arrow[]{
        down ? ImVec2(center.x-span,center.y-depth) : ImVec2(center.x-depth,center.y-span),
        down ? ImVec2(center.x,center.y+depth) : ImVec2(center.x+depth,center.y),
        down ? ImVec2(center.x+span,center.y-depth) : ImVec2(center.x-depth,center.y+span)
    };
    draw->AddPolyline(arrow,3,ink,0,std::max(1.f,disclosureGlyph*.16f));
    return pressed;
};

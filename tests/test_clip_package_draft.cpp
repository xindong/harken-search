#include "clippackage/Draft.h"
#include "clippackage/ReaperDropPlan.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

using namespace harken::clippackage;

int main(int argc, char** argv)
{
    assert(argc == 2);
    const auto folder = std::filesystem::u8path(argv[1]);
    std::filesystem::create_directories(folder);
    const auto draftPath = folder / "draft.harkendraft";
    const std::string asset = (folder / std::filesystem::u8path(u8"尾音.wav")).u8string();
    std::ofstream(std::filesystem::u8path(asset), std::ios::binary) << "original";

    Draft editor;
    const DraftSource tail{asset, u8"尾音", 980000};
    assert(!editor.Add({tail, {"", "Bad", 540000}}, 0));
    assert(editor.Content().tracks.empty());
    assert(editor.Add({tail, tail, tail}, 0));
    assert(editor.Content().tracks.size() == 3);
    const auto first = editor.Content().tracks[0].clips[0].id;
    const auto second = editor.Content().tracks[1].clips[0].id;
    const auto third = editor.Content().tracks[2].clips[0].id;
    assert(!editor.Move(second, 0, 120000));
    assert(!editor.Move(second, 1, -1));
    assert(editor.Move(second, 1, 120000));
    auto clip = *editor.Find(third);
    clip.start = 320000;
    clip.sourceIn = 80000;
    clip.length = 780000;
    clip.fadeIn = 20000;
    clip.fadeOut = 180000;
    clip.gainDb = -6;
    assert(editor.Replace(third, clip));
    assert(DraftEnd(editor.Content()) == 1100000);
    assert(ReaperDropTime(9, 11, 50, 100) == 10);
    assert(!ReaperDropTime(9, 11, 100, 100));
    assert(!ReaperDropTime(11, 9, 50, 100));
    const auto placement = ReaperPlacement(clip, 10);
    assert(std::abs(placement.position - 10.320) < 1e-8);
    assert(placement.sourceIn == .08 && placement.fadeOut == .18 && placement.length == .78);
    assert(std::abs(placement.gain - .5011872336) < 1e-8);
    assert(!editor.Split(third, 1000000));
    assert(editor.Split(third, 750000));
    assert(editor.Content().tracks[2].clips.size() == 2);
    const auto& right = editor.Content().tracks[2].clips[1];
    assert(right.start == 750000 && right.sourceIn == 510000);
    assert(right.length == 350000 && right.fadeIn == 0 && right.fadeOut == 180000);
    assert(editor.Undo());
    assert(editor.Find(third)->length == 780000);
    assert(editor.Add({tail}, 1200000, 2));
    assert(editor.Content().tracks.size() == 3 && editor.Content().tracks[2].clips.size() == 2);
    assert(editor.Reorder(2, 0));
    assert(editor.Content().tracks[0].clips[0].id == third);
    assert(editor.Move(first, 0, 2200000));
    assert(editor.Rename(0, u8"冲击尾音"));
    assert(SaveDraft(draftPath, editor.Content()));
    const auto recovered = LoadDraft(draftPath);
    assert(recovered && recovered->tracks[0].name == u8"冲击尾音");
    assert(recovered->tracks[0].clips[0].path == asset);
    assert(recovered->tracks[0].clips[0].gainDb == -6);
    auto invalid = *recovered;
    invalid.tracks[0].clips[1].id = invalid.tracks[0].clips[0].id;
    assert(!SaveDraft(draftPath, invalid));
    assert(LoadDraft(draftPath)->tracks[0].clips[0].id == third);
    std::ifstream sourceFile(std::filesystem::u8path(asset), std::ios::binary);
    std::string original;
    sourceFile >> original;
    assert(original == "original");

    assert(editor.SetTrackColor(0, 0x719cba));
    assert(editor.ToggleTrackSolo(1));
    assert(editor.ToggleTrackSolo(2));
    assert(editor.ToggleTrackMute(1));
    assert(DraftAudibleTracks(editor.Content()) == std::vector<bool>({false, false, true}));
    assert(editor.RemoveTrack(1));
    assert(editor.TrackOf(second) == 1 && editor.TrackOf(first) == 0);
    assert(DraftAudibleTracks(editor.Content()) == std::vector<bool>({false, true}));
    assert(editor.Undo());
    assert(editor.Content().tracks.size() == 3 && editor.Content().tracks[0].color == 0x719cba);
    assert(editor.Redo());
    assert(editor.Content().tracks.size() == 2);
    assert(editor.Undo());
    assert(editor.ToggleTrackSolo(2));
    assert(editor.ToggleTrackSolo(1));
    assert(!editor.CanRedo());
    assert(DraftAudibleTracks(editor.Content()) == std::vector<bool>({true, false, true}));
    assert(SaveDraft(draftPath, editor.Content()));
    const auto arranged = LoadDraft(draftPath);
    assert(arranged && arranged->tracks[0].color == 0x719cba);
    assert(!arranged->tracks[1].muted && !arranged->tracks[1].solo);
    assert(DraftGainAt(clip, 10000) > .25 && DraftGainAt(clip, 10000) < .26);
    assert(DraftGainAt(clip, clip.length) == 0.0);
    assert(DraftWaveformBuckets(10) == 512);
    assert(DraftWaveformBuckets(512) == 512);
    assert(DraftWaveformBuckets(513) == 1024);
    assert(DraftWaveformBuckets(9000) == 16384);
    assert(DraftWaveformBuckets(40000) == 16384);
    assert(!DraftWaveformNeedsDetail(1000000, 1000000, 400));
    assert(DraftWaveformNeedsDetail(1000000, 1000000, 4000));
    assert(DraftWaveformNeedsDetail(60000000, 2000000, 800));
    assert(!editor.Paste(clip, 0, 340000));
    assert(editor.Paste(clip, 0, 3800000));
    const auto& pasted = editor.Content().tracks[0].clips.back();
    assert(pasted.id != clip.id && pasted.start == 3800000 && pasted.sourceIn == clip.sourceIn);
    assert(editor.RemoveTrack(0));
    assert(!editor.Find(first) && !editor.Find(third));
    assert(editor.Undo());
    assert(editor.Find(first) && editor.Find(third));

    // Fade curves follow Audacity's Adjustable Fade presets, mirrored at the end.
    assert(DraftFadeCurve(FadeShape::Linear, .25) == .25);
    assert(std::abs(DraftFadeCurve(FadeShape::SCurve, .5) - .5) < 1e-12);
    assert(DraftFadeCurve(FadeShape::SCurve, .25) < .25);
    assert(std::abs(DraftFadeCurve(FadeShape::Rounded, .25) - .5) < 1e-12);
    assert(DraftFadeCurve(FadeShape::Exponential, .5) < .04);
    assert(std::abs(DraftFadeCurve(FadeShape::Logarithmic, .5) - .7071) < 1e-3);
    for (const auto shape : FadeShapes) {
        assert(DraftFadeCurve(shape, 0) == 0 && DraftFadeCurve(shape, 1) == 1);
        assert(FadeShapeFromKey(FadeShapeKey(shape)) == shape);
        for (int step = 1; step < 64; ++step)
            assert(DraftFadeCurve(shape, step / 64.0) >= DraftFadeCurve(shape, (step - 1) / 64.0));
    }
    assert(!FadeShapeFromKey("steep"));
    auto shaped = clip;
    shaped.fadeInShape = FadeShape::SCurve;
    shaped.fadeOutShape = FadeShape::Exponential;
    const auto unity = std::pow(10.0, shaped.gainDb / 20.0);
    assert(std::abs(DraftGainAt(shaped, 5000) - unity * DraftFadeCurve(FadeShape::SCurve, .25)) < 1e-12);
    assert(std::abs(DraftGainAt(shaped, shaped.length - 90000) -
                    unity * DraftFadeCurve(FadeShape::Exponential, .5)) < 1e-12);

    // Folders: the branch of a track follows it, like REAPER folder tracks.
    Draft folders;
    const DraftSource attack{asset, "Attack", 540000}, body{asset, "Body", 565000};
    assert(folders.Add({attack, body, tail}, 0, std::nullopt, u8"素材组"));
    auto& grouped = folders.Content().tracks;
    assert(grouped.size() == 4 && grouped[0].name == u8"素材组" && grouped[0].clips.empty());
    assert(grouped[1].depth == 1 && grouped[2].depth == 1 && grouped[3].depth == 1);
    assert(DraftIsFolder(folders.Content(), 0) && !DraftIsFolder(folders.Content(), 1));
    assert(DraftParent(folders.Content(), 2) == 0 && !DraftParent(folders.Content(), 0));
    assert(folders.WrapTrack(2, "Inner"));
    assert(grouped.size() == 5 && grouped[2].name == "Inner" && grouped[2].depth == 1 && grouped[3].depth == 2);
    assert(DraftBranchEnd(folders.Content(), 2) == 4 && DraftBranchEnd(folders.Content(), 0) == 5);
    assert(folders.SetCollapsed(2, true));
    assert(DraftVisibleTracks(folders.Content()) == std::vector<std::size_t>({0, 1, 2, 4}));
    assert(!folders.SetCollapsed(1, true));
    assert(folders.ToggleTrackMute(2));
    assert(DraftAudibleTracks(folders.Content()) == std::vector<bool>({true, true, false, false, true}));
    assert(folders.ToggleTrackMute(2));
    assert(folders.ToggleTrackSolo(2));
    assert(DraftAudibleTracks(folders.Content()) == std::vector<bool>({false, false, true, true, false}));
    assert(folders.ToggleTrackSolo(0));
    assert(DraftAudibleTracks(folders.Content()) == std::vector<bool>({true, true, true, true, true}));
    assert(folders.ToggleTrackSolo(0) && folders.ToggleTrackSolo(2));
    assert(!folders.MoveTrackInto(0, 3));
    assert(folders.MoveTrackInto(4, 2));
    assert(grouped[4].name == u8"尾音" && grouped[4].depth == 2 && !grouped[2].collapsed);
    assert(folders.MoveTrackInto(2, std::nullopt));
    assert(grouped[1].name == "Attack" && grouped[2].name == "Inner" && grouped[2].depth == 0);
    assert(grouped[3].depth == 1 && grouped[4].depth == 1);
    assert(folders.CanMoveTrack(2, true) && !folders.CanMoveTrack(1, true) && !folders.CanMoveTrack(2, false));
    assert(folders.MoveTrack(2, true));
    assert(grouped[0].name == "Inner" && grouped[1].name == "Body" && grouped[3].name == u8"素材组");
    assert(grouped[4].name == "Attack" && grouped[4].depth == 1);
    assert(folders.AddChildTrack(4, "Layer") && grouped[5].depth == 2 && grouped[5].name == "Layer");
    assert(SaveDraft(draftPath, folders.Content()));
    const auto nested = LoadDraft(draftPath);
    assert(nested && nested->tracks.size() == 6);
    for (std::size_t index = 0; index < nested->tracks.size(); ++index)
        assert(nested->tracks[index].depth == grouped[index].depth &&
               nested->tracks[index].name == grouped[index].name);
    const auto branchClips = grouped[0].clips.size() + grouped[1].clips.size() + grouped[2].clips.size();
    assert(branchClips == 2);
    assert(folders.RemoveTrack(0));
    assert(grouped.size() == 3 && grouped[0].name == u8"素材组");
    assert(folders.Undo() && grouped.size() == 6);
    auto broken = folders.Content();
    broken.tracks[1].depth = 3;
    assert(!ValidDraft(broken) && !SaveDraft(draftPath, broken));

    // Shapes and folders survive a save; drafts from the first version still open.
    Draft shapedDraft;
    assert(shapedDraft.Add({tail}, 0));
    auto curved = shapedDraft.Content().tracks[0].clips[0];
    curved.fadeIn = 100000;
    curved.fadeOut = 200000;
    curved.fadeInShape = FadeShape::Rounded;
    curved.fadeOutShape = FadeShape::SCurve;
    assert(shapedDraft.Replace(curved.id, curved));
    assert(SaveDraft(draftPath, shapedDraft.Content()));
    const auto reopened = LoadDraft(draftPath);
    assert(reopened && reopened->tracks[0].clips[0].fadeInShape == FadeShape::Rounded &&
           reopened->tracks[0].clips[0].fadeOutShape == FadeShape::SCurve);
    const auto legacyPath = folder / "legacy.harkendraft";
    std::ofstream(legacyPath, std::ios::binary)
        << "<harken_draft version=\"1\" title=\"Old\"><track name=\"A\"><clip id=\"3\" name=\"Tail\" path=\""
        << asset << "\" start=\"0\" source_in=\"0\" length=\"500000\" source_length=\"980000\" fade_in=\"0\""
        << " fade_out=\"100000\" gain_db=\"0\"/></track></harken_draft>";
    const auto legacy = LoadDraft(legacyPath);
    assert(legacy && legacy->tracks[0].depth == 0 && legacy->tracks[0].clips[0].fadeOutShape == FadeShape::Linear);
    std::ofstream(legacyPath, std::ios::binary)
        << "<harken_draft version=\"2\" title=\"Bad\"><track name=\"A\"><clip id=\"3\" name=\"Tail\" path=\""
        << asset << "\" start=\"0\" source_in=\"0\" length=\"500000\" source_length=\"980000\" fade_in=\"0\""
        << " fade_out=\"100000\" gain_db=\"0\" fade_out_shape=\"steep\"/></track></harken_draft>";
    assert(!LoadDraft(legacyPath));
}

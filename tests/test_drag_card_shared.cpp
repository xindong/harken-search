#include "AudioDragCard.h"
#include "DragRenderFile.h"

#include <cassert>
#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    using namespace HarkenSearch::AudioDragCard;
    namespace fs = std::filesystem;
    assert(argc == 2);
    assert(BuildDragCardEnvelope({}, 2, 76).empty());
    assert(BuildDragCardEnvelope({1}, 2, 2).empty());
    assert(BuildDragCardEnvelope({1}, 1, 0).empty());
    const auto wave = BuildDragCardEnvelope({-.2f,.6f,.1f,.7f,1.5f,0,0,0}, 2, 2);
    assert(wave.size() == 2 && wave[0] == .7f && wave[1] == 1.f);
    assert(BuildDragCardEnvelope({0,0}, 0, 2) == std::vector<float>({0,0}));
    const auto dir = fs::u8path(argv[1]);
    const auto target = dir / fs::u8path("风 声_vol.wav");
    fs::path stage;
    {
        DragRenderFile output(target.u8string(), true);
        stage = fs::u8path(output.path());
        assert(!stage.empty() && stage != target);
        std::ofstream(stage) << "processed";
        assert(!fs::exists(target) && output.publish());
        assert(fs::equivalent(stage, target));
    }
    assert(!fs::exists(stage) && fs::file_size(target) == 9);
    {
        DragRenderFile collision(target.u8string(), true);
        std::ofstream(fs::u8path(collision.path())) << "replacement";
        assert(!collision.publish());
    }
    assert(fs::file_size(target) == 9);
    {
        DragRenderFile aborted((dir/"cancel.wav").u8string(), true);
        stage = fs::u8path(aborted.path());
        std::ofstream(stage) << "not complete";
    }
    assert(!fs::exists(stage) && !fs::exists(dir/"cancel.wav"));
    DragRenderFile direct((dir/"unchanged.wav").u8string(), false);
    assert(direct.path() == (dir/"unchanged.wav").u8string());
    std::cout << "PASS envelope, renamed hard link, collision, aborted render and direct path\n";
}

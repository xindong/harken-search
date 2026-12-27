// One process per Mac plugin. Only this executable loads third-party code.
// UI calls go back to the same HkHostApi used on Windows. Spectral analysis
// stays in this process so audio buffers never cross the UI connection.
#include "platform/plugin_wire_macos.h"
#include "SpectrogramColumnRenderer.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <deque>
#include <mutex>
#include <thread>
#include <sys/stat.h>

struct HkHost {};
namespace {
using namespace harken::plugins::wire;
using H = const HkHost*;
using U = uint32_t;
using I = int32_t;
using S = const char*;
const auto ui = std::this_thread::get_id();
std::mutex logMutex;
std::vector<Json> logs;
std::deque<std::string> strings;

void Log(H, I level, S text) {
    if (!text) return;
    std::lock_guard lock(logMutex);
    if (logs.size()<256) logs.push_back({"log",level,text});
}
void FlushLogs() {
    std::vector<Json> pending;
    { std::lock_guard lock(logMutex); pending.swap(logs); }
    for (const auto& log:pending) { Send(socketFd,log); Receive(socketFd); }
}

Json Ask(const Json& message) {
    if (ui!=std::this_thread::get_id()) {
        Log(nullptr,HK_LOG_ERROR,"called Harken from its own thread");
        throw std::logic_error("off-thread UI call");
    }
    Send(socketFd,message);
    return Receive(socketFd);
}
S Text(const Json& message) {
    strings.push_back(Ask(message).get<std::string>());
    return strings.back().c_str();
}
I Read(const Json& message,char* out,U cap) {
    auto r=Ask(message);
    Copy(r.at(1),out,cap);
    return r.at(0);
}
const HkLook look{sizeof(HkLook),
    [](H h,I role,float alpha)->U{
        if (ui!=std::this_thread::get_id()) { Log(h,HK_LOG_ERROR,"called Harken from its own thread"); return 0; }
        return Ask({"look",0,role,alpha});
    },
    [](H){return Text({"look",1});},
    [](H,S key){return Text({"look",2,key});},
    [](H)->float{return Ask({"look",3});}
};
const HkCanvas canvas{sizeof(HkCanvas),
    [](H,const HkRect* r,U n,U color,float radius){
        if (r && n) Ask({"canvas",0,std::vector<HkRect>(r,r+n),color,radius});
    },
    [](H,HkRect r,U c,float t,float radius){Ask({"canvas",1,r,c,t,radius});},
    [](H,float x,float y,float a,float b,U c,float t){Ask({"canvas",2,x,y,a,b,c,t});},
    [](H,float x,float y,float radius,U c,float t){Ask({"canvas",3,x,y,radius,c,t});},
    [](H,float x,float y,float w,U c,S s){if (s) Ask({"canvas",4,x,y,w,c,s});},
    [](H,S s,float wrap,float* w,float* h){
        auto r=Ask({"canvas",5,s?s:"",wrap});
        if (w) *w=r.at(0);
        if (h) *h=r.at(1);
    },
    [](H,S id,HkRect r,S label,U flags)->I{return Ask({"canvas",6,id,r,label,flags});},
    [](H,S id,HkRect r)->U{return Ask({"canvas",7,id,r});},
    [](H,S text){if (text) Ask({"canvas",8,text});},
    [](H,HkRect r){Ask({"canvas",9,r});},
    [](H){Ask({"canvas",10});},
    [](H,uint64_t image,U w,U h,const uint8_t* data)->uint64_t{
        if (!data || !w || !h || w>8192 || h>8192 || size_t(w)*h*4>=maxBytes) return 0;
        return Ask({"canvas",11,image,w,h,Json::binary(std::vector<uint8_t>(data,data+size_t(w)*h*4))});
    },
    [](H,uint64_t id){Ask({"canvas",12,id});},
    [](H,uint64_t id,HkRect target,HkRect source){Ask({"canvas",13,id,target,source});}
};
const HkInput input{sizeof(HkInput),
    [](H,HkPointer* p){
        if (!p || p->size<sizeof(HkPointer)) return;
        auto a=Ask({"input",0});
        *p={p->size,a.at(0),a.at(1),a.at(2),a.at(3),a.at(4),a.at(5),a.at(6)};
    },
    [](H){Ask({"input",1});},
    [](H)->I{return Ask({"input",2});},
    [](H,float x,float y)->I{return Ask({"input",3,x,y});}
};
const HkMenu menu{sizeof(HkMenu),
    [](H,S id){Ask({"menu",0,id});},
    [](H,S id,const HkMenuItem* items,U count)->I{
        Json list=Json::array();
        for (U i=0;items && i<count;++i) {
            auto& m=items[i];
            list.push_back({m.id,m.parent,m.label?m.label:"",m.flags});
        }
        return Ask({"menu",1,id,list});
    },
    [](H,S id,S title,S text,const S* buttons,U count)->I{
        if (!buttons || !count || count>4) return 0;
        return Ask({"menu",2,id,title,text?text:"",std::vector<std::string>(buttons,buttons+count)});
    }
};
Json Drag(U targets,const HkDragCard* card) {
    if (card && card->size<sizeof(HkDragCard)) card=nullptr;
    std::vector<float> peaks;
    if (card && card->peaks) peaks.assign(card->peaks,card->peaks+std::min(100000u,card->peak_count));
    return {"drag",targets,card && card->title?card->title:"",card?card->source:HkRect{},peaks};
}
const HkDrag drag{sizeof(HkDrag),
    [](H,const S* paths,U n,U targets,const HkDragCard* card)->I{
        if (!paths || !n || n>1000) return 0;
        auto message=Drag(targets,card);
        message.push_back(std::vector<std::string>(paths,paths+n));
        return Ask(message);
    },
    [](H,U targets,const HkDragCard* card){Ask(Drag(targets,card));}
};
const HkSpectrogram spectrogram{sizeof(HkSpectrogram),
    [](U rate,float seconds,HkSpectrogramShape* shape)->void*{
        if (!shape || shape->size<sizeof(*shape) || !rate || !(seconds>0)) return nullptr;
        shape->window=ComputeReadableSpectrogramAnalysisFftSize(GetReadableSpectrogramPreset().fftSize,seconds);
        shape->height=ComputeReadableSpectrogramTextureHeight(shape->window/2);
        try { return new SpectrogramColumnRenderer(shape->window,rate,seconds,shape->height); }
        catch (...) { return nullptr; }
    },
    [](void* p,const float* data,uint64_t n,int64_t center,uint8_t* rgba,U stride){
        if (p && data && rgba && stride>=4) static_cast<SpectrogramColumnRenderer*>(p)->Render(data,n,center,rgba,stride);
    },
    [](void* p){delete static_cast<SpectrogramColumnRenderer*>(p);},
    [](H)->float{return Ask({"share"});}
};
const HkSettings settings{sizeof(HkSettings),
    [](H,S k,char* out,U cap){return Read({"settings",k},out,cap);},
    [](H,S k,S v){Ask({"settings",k,v});},
    [](H){Ask({"settings"});}
};
const HkFiles files{sizeof(HkFiles),
    [](H,char* out,U cap){return Read({"files",0},out,cap);},
    [](H,char* out,U cap){return Read({"files",1},out,cap);},
    [](H,S name,char* out,U cap){return Read({"files",2,name?name:""},out,cap);},
    [](H,char* out,U cap){return Read({"files",3},out,cap);}
};
const HkLibrary library{sizeof(HkLibrary),
    [](H,char* out,U cap){return Read({"library"},out,cap);},
    [](H,S name,const S* paths,U n,int64_t id)->I{
        if (!paths || !n || n>10000) return 0;
        return Ask({"library",name,std::vector<std::string>(paths,paths+n),id});
    },
    [](H,U i,int64_t* id,char* out,U cap)->I{
        auto r=Ask({"library",i});
        Copy(r.at(1),out,cap);
        if (id) *id=r.at(2);
        return r.at(0);
    }
};
const HkPlayer player{sizeof(HkPlayer),
    [](H,S path,I play){if (path) Ask({"player",0,path,play});},
    [](H,char* out,U cap){return Read({"player",1},out,cap);},
    [](H,char* out,U cap){return Read({"player",2},out,cap);},
    [](H)->float{return Ask({"player",3});}
};
bool hasPlayer=false, hasLibrary=false;
const void* Capability(H,S id) {
    if (!id) return nullptr;
    const std::string_view name=id;
    if (name=="harken.look/1") return &look;
    if (name=="harken.canvas/1") return &canvas;
    if (name=="harken.input/1") return &input;
    if (name=="harken.menu/1") return &menu;
    if (name=="harken.drag/1") return &drag;
    if (name=="harken.spectrogram/1") return &spectrogram;
    if (name=="harken.settings/1") return &settings;
    if (name=="harken.files/1") return &files;
    if (name=="harken.library/1" && hasLibrary) return &library;
    if (name=="harken.player/1" && hasPlayer) return &player;
    return nullptr;
}

HkHost host;
const HkHostApi api{sizeof(HkHostApi),HARKEN_PLUGIN_API_MAJOR,HARKEN_PLUGIN_API_MINOR,&host,Capability,Log};
HkPluginApi calls{};
HkPlugin* instance=nullptr;

bool Create(bool panel) {
    char path[PATH_MAX];
    struct stat file{},onDisk{};
    if (fcntl(libraryFd,F_GETPATH,path)<0 || fstat(libraryFd,&file) || !S_ISREG(file.st_mode) ||
        lstat(path,&onDisk) || file.st_dev!=onDisk.st_dev || file.st_ino!=onDisk.st_ino) return false;
    void* module=dlopen(path,RTLD_LOCAL|RTLD_NOW|RTLD_FIRST);
    if (!module) { Log(&host,HK_LOG_ERROR,dlerror()); return false; }
    auto entry=reinterpret_cast<HkPluginEntry>(dlsym(module,HARKEN_PLUGIN_ENTRY_NAME));
    const auto* table=entry?entry(api.api_major,api.api_minor):nullptr;
    if (!table) return false;
    std::memcpy(&calls,table,std::min<size_t>(table->size,sizeof(calls)));
    if (!calls.create || !calls.destroy || (panel && !calls.draw_panel)) return false;
    hasLibrary=Ask({"supports","harken.library/1"});
    hasPlayer=Ask({"supports","harken.player/1"});
    instance=calls.create(&api);
    return instance!=nullptr;
}
Json Invoke(const Json& a) {
    const auto& op=a.at(0).get_ref<const std::string&>();
    if (op=="create") return Create(a.at(1));
    if (op=="destroy") calls.destroy(instance);
    else if (op=="tick") {
        strings.clear();
        if (calls.tick) calls.tick(instance);
    } else if (op=="draw" && calls.draw_panel) {
        HkPanelFrame frame{sizeof(HkPanelFrame),a.at(1),a.at(2),a.at(3)};
        calls.draw_panel(instance,&frame);
    } else if (op=="stop") return calls.stop?calls.stop(instance,a.at(1)):int(HK_STOPPED);
    else if (op=="setting" && calls.setting_changed) calls.setting_changed(instance,Str(a.at(1)),Str(a.at(2)));
    else if (op=="option") {
        char value[1024]{},label[512]{};
        int n=calls.setting_option?calls.setting_option(instance,Str(a.at(1)),a.at(2),value,sizeof(value),label,sizeof(label)):0;
        value[sizeof(value)-1]=label[sizeof(label)-1]=0;
        return {n,value,label};
    } else if (op=="info") {
        char text[1024]{};
        int n=calls.setting_text?calls.setting_text(instance,Str(a.at(1)),text,sizeof(text)):0;
        text[sizeof(text)-1]=0;
        return {n,text};
    } else if (op=="dropped" && calls.dropped) calls.dropped(instance,a.at(1),a.at(2));
    else if (op=="closed" && calls.panel_closed) calls.panel_closed(instance);
    return nullptr;
}
}

int main() {
    try {
        for (;;) {
            auto request=Receive(socketFd);
            auto result=Invoke(request);
            FlushLogs();
            Send(socketFd,{"done",result});
            if (request.at(0)=="destroy") return 0;
        }
    } catch (...) { return 1; }
}

#include "platform/plugin_module.h"
#include "platform/plugin_wire_macos.h"
#include "platform/harken_user_data_layout.h"
#include "plugins/PluginHost.h"

#include <fcntl.h>
#include <filesystem>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace harken::plugins {
using namespace wire;
namespace {
struct Strings {
    std::vector<const char*> items;
    explicit Strings(const Json& array, size_t max) {
        if (!array.is_array() || array.size() > max) throw std::length_error("plugin list");
        for (const auto& item : array) items.push_back(Str(item));
    }
};

// The parent always dispatches via the actual capability table. The child cannot
// grant itself a capability, change its identity or choose an arbitrary function.
Json Dispatch(const HkHostApi& api, const Json& a) {
    const auto* h = api.host;
    const auto& op = a.at(0).get_ref<const std::string&>();
    auto cap = [&](const char* name) { return api.get_capability(h, name); };
    auto s = [&](int index) { return Str(a.at(index)); };
    char out[16384]{};
    int n = 0;
    if (op == "log") api.log(h, a.at(1), s(2));
    else if (op == "supports") return cap(s(1)) != nullptr;
    else if (op == "look") {
        auto* f = static_cast<const HkLook*>(cap("harken.look/1"));
        switch (a.at(1).get<int>()) {
        case 0: return f->color(h,a.at(2),a.at(3));
        case 1: return f->language(h);
        case 2: return f->text(h,s(2));
        default: return f->line_height(h);
        }
    } else if (op == "canvas") {
        auto* f = static_cast<const HkCanvas*>(cap("harken.canvas/1"));
        switch (a.at(1).get<int>()) {
        case 0: {
            auto rects = a.at(2).get<std::vector<HkRect>>();
            f->fill_rects(h,rects.data(),rects.size(),a.at(3),a.at(4));
            break;
        }
        case 1: f->outline(h,a.at(2),a.at(3),a.at(4),a.at(5)); break;
        case 2: f->line(h,a.at(2),a.at(3),a.at(4),a.at(5),a.at(6),a.at(7)); break;
        case 3: f->circle(h,a.at(2),a.at(3),a.at(4),a.at(5),a.at(6)); break;
        case 4: f->text(h,a.at(2),a.at(3),a.at(4),a.at(5),s(6)); break;
        case 5: {
            float w=0, height=0;
            f->text_size(h,s(2),a.at(3),&w,&height);
            return {w,height};
        }
        case 6: return f->button(h,s(2),a.at(3),s(4),a.at(5));
        case 7: return f->area(h,s(2),a.at(3));
        case 8: f->tooltip(h,s(2)); break;
        case 9: f->clip_push(h,a.at(2)); break;
        case 10: f->clip_pop(h); break;
        case 11: {
            const auto w=a.at(3).get<uint32_t>(), height=a.at(4).get<uint32_t>();
            const auto& pixels=a.at(5).get_binary();
            if (w>8192 || height>8192 || pixels.size()!=size_t(w)*height*4) return 0;
            return f->image_update(h,a.at(2),w,height,pixels.data());
        }
        case 12: f->image_free(h,a.at(2)); break;
        case 13: f->image_draw(h,a.at(2),a.at(3),a.at(4)); break;
        }
    } else if (op == "input") {
        auto* f = static_cast<const HkInput*>(cap("harken.input/1"));
        switch (a.at(1).get<int>()) {
        case 0: {
            HkPointer p{sizeof(HkPointer)};
            f->pointer(h,&p);
            return {p.x,p.y,p.wheel,p.down,p.pressed,p.released,p.keys};
        }
        case 1: f->use_wheel(h); break;
        case 2: return f->escape_pressed(h);
        case 3: return f->is_drag(h,a.at(2),a.at(3));
        }
    } else if (op == "menu") {
        auto* f = static_cast<const HkMenu*>(cap("harken.menu/1"));
        if (a.at(1)==0) f->open(h,s(2));
        else if (a.at(1)==1) {
            std::vector<HkMenuItem> items;
            for (const auto& i:a.at(3)) items.push_back({i.at(0),i.at(1),Str(i.at(2)),i.at(3)});
            return f->menu(h,s(2),items.data(),items.size());
        } else {
            Strings buttons(a.at(5),4);
            return f->confirm(h,s(2),s(3),s(4),buttons.items.data(),buttons.items.size());
        }
    } else if (op == "drag") {
        auto* f = static_cast<const HkDrag*>(cap("harken.drag/1"));
        auto peaks=a.at(4).get<std::vector<float>>();
        HkDragCard card{sizeof(HkDragCard),s(2),a.at(3),peaks.data(),static_cast<uint32_t>(peaks.size())};
        if (a.size()==6) {
            Strings paths(a.at(5),1000);
            return f->files(h,paths.items.data(),paths.items.size(),a.at(1),&card);
        }
        f->inside(h,a.at(1),&card);
    } else if (op == "share") {
        return static_cast<const HkSpectrogram*>(cap("harken.spectrogram/1"))->share(h);
    } else if (op == "settings") {
        auto* f = static_cast<const HkSettings*>(cap("harken.settings/1"));
        if (a.size()==1) f->open(h);
        else if (a.size()==3) f->set(h,s(1),s(2));
        else { n=f->get(h,s(1),out,sizeof(out)); return {n,out}; }
    } else if (op == "files") {
        auto* f = static_cast<const HkFiles*>(cap("harken.files/1"));
        switch (a.at(1).get<int>()) {
        case 0: n=f->data_folder(h,out,sizeof(out)); break;
        case 1: n=f->export_folder(h,out,sizeof(out)); break;
        case 2: n=f->ask_save(h,s(2),out,sizeof(out)); break;
        case 3: n=f->ask_folder(h,out,sizeof(out)); break;
        }
        return {n,out};
    } else if (op == "library") {
        auto* f = static_cast<const HkLibrary*>(cap("harken.library/1"));
        if (!f) throw std::runtime_error("undeclared library access");
        if (a.size()==4) {
            Strings files(a.at(2),10000);
            return f->add_files(h,s(1),files.items.data(),files.items.size(),a.at(3));
        }
        int64_t id=0;
        n=a.size()==1 ? f->current(h,out,sizeof(out)) : f->playlist_at(h,a.at(1),&id,out,sizeof(out));
        return {n,out,id};
    } else if (op == "player") {
        auto* f = static_cast<const HkPlayer*>(cap("harken.player/1"));
        if (!f) throw std::runtime_error("undeclared player access");
        if (a.at(1)==0) f->load(h,s(2),a.at(3));
        else if (a.at(1)==3) return f->waveform_scale(h);
        else {
            n=a.at(1)==1 ? f->loaded(h,out,sizeof(out)) : f->output_name(h,out,sizeof(out));
            return {n,out};
        }
    } else throw std::runtime_error("unknown plugin request");
    return nullptr;
}
}

struct MacWorker {
    const HkHostApi& api;
    pid_t pid = -1;
    int fd = -1;

    explicit MacWorker(const HkHostApi& table) : api(table) {}
    ~MacWorker() {
        if (fd>=0) close(fd);
        if (pid>0) {
            kill(pid,SIGKILL);
            while (waitpid(pid,nullptr,0)<0 && errno==EINTR) {}
        }
    }
    void Start(int library) {
        char path[PATH_MAX];
        uint32_t size=sizeof(path);
        if (_NSGetExecutablePath(path,&size)) throw std::runtime_error("host path");
        auto helper=(std::filesystem::path(path).parent_path()/"HarkenPluginWorker").string();
        int sockets[2];
        if (socketpair(AF_UNIX,SOCK_STREAM,0,sockets)) throw std::runtime_error("plugin socket");
        fd=sockets[0];
        int yes=1;
        timeval timeout{3,0};
        posix_spawn_file_actions_t files;
        posix_spawnattr_t attr;
        int error=posix_spawn_file_actions_init(&files);
        if (!error) {
            error=posix_spawnattr_init(&attr);
            if (!error) {
                char* args[]={helper.data(),nullptr};
                error=setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes)) ||
                      setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout)) ||
                      setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout)) ||
                      posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT) ||
                      posix_spawn_file_actions_adddup2(&files,sockets[1],socketFd) ||
                      posix_spawn_file_actions_adddup2(&files,library,libraryFd) ||
                      posix_spawn(&pid,helper.c_str(),&files,&attr,args,environ);
                posix_spawnattr_destroy(&attr);
            }
            posix_spawn_file_actions_destroy(&files);
        }
        close(sockets[1]);
        if (error) { pid=-1; throw std::runtime_error("cannot start HarkenPluginWorker"); }
    }

    Json Call(const Json& message) {
        Send(fd,message);
        for (unsigned i=0; i<16384; ++i) {
            auto msg=Receive(fd);
            if (msg.at(0)=="done") return std::move(msg.at(1));
            Send(fd,Dispatch(api,msg));
        }
        throw std::runtime_error("plugin callback limit");
    }
};

static MacWorker& Worker(HkPlugin* p) { return *reinterpret_cast<MacWorker*>(p); }
static const HkPluginApi remote = {
    sizeof(HkPluginApi), nullptr,
    [](HkPlugin* p){ Worker(p).Call({"destroy"}); },
    [](HkPlugin* p,const HkPanelFrame* f){ Worker(p).Call({"draw",f->area,f->scale,f->frame}); },
    [](HkPlugin* p){ Worker(p).Call({"tick"}); },
    [](HkPlugin* p,int32_t reason){ return Worker(p).Call({"stop",reason}).get<int32_t>(); },
    [](HkPlugin* p,const char* k,const char* v){ Worker(p).Call({"setting",k,v}); },
    [](HkPlugin* p,const char* k,uint32_t i,char* v,uint32_t vc,char* l,uint32_t lc){
        auto r=Worker(p).Call({"option",k,i});
        Copy(r.at(1),v,vc); Copy(r.at(2),l,lc);
        return r.at(0).get<int32_t>();
    },
    [](HkPlugin* p,const char* k,char* out,uint32_t cap){
        auto r=Worker(p).Call({"info",k});
        Copy(r.at(1),out,cap);
        return r.at(0).get<int32_t>();
    },
    [](HkPlugin* p,int32_t target,int64_t id){ Worker(p).Call({"dropped",target,id}); },
    [](HkPlugin* p){ Worker(p).Call({"closed"}); }
};
}

namespace Platform::PluginModule {
std::string SharedFolder(const std::string& name) {
    // Match settings and databases, including redirected test and preview profiles.
    const auto base = HarkenUserData::WideToUtf8Path(HarkenUserData::EnsureLayout().activeSettingsDir);
    return base.empty() ? std::string{} : base+"/"+name;
}
std::string MusicFolder() {
    const char* home=getenv("HOME");
    return home && *home ? std::string(home)+"/Music" : std::string{};
}
bool SecureFolder(const std::string& path) {
    struct stat st{};
    return !lstat(path.c_str(),&st) && S_ISDIR(st.st_mode) && st.st_uid==geteuid() &&
           !(st.st_mode & (S_IWGRP|S_IWOTH));
}
Module::~Module() { if (file_) fclose(static_cast<FILE*>(file_)); }
bool Module::Pin(const std::string& path) {
    int fd=open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if (fd<0) return false;
    struct stat st{};
    if (!fstat(fd,&st) && S_ISREG(st.st_mode)) file_=fdopen(fd,"rb");
    if (!file_) close(fd);
    path_=path;
    return file_!=nullptr;
}
void Module::StartWorker(harken::plugins::Plugin& plugin) {
    using namespace harken::plugins;
    const int fd=fileno(static_cast<FILE*>(file_));
    struct stat original{},current{};
    if (fstat(fd,&original) || lstat(path_.c_str(),&current) ||
        original.st_ino!=current.st_ino || original.st_dev!=current.st_dev) return;
    // Reserve the two fixed descriptors in the worker independently of the
    // parent descriptor numbers (in particular, library can itself be fd 3).
    const int file=fcntl(fd,F_DUPFD_CLOEXEC,5);
    if (file<0) return;
    auto worker=std::make_shared<MacWorker>(plugin.api);
    try { worker->Start(file); } catch (...) { close(file); throw; }
    close(file);
    if (!worker->Call({"create",plugin.manifest.panel.has_value()}).get<bool>()) return;
    plugin.worker=worker;
    plugin.instance=reinterpret_cast<HkPlugin*>(worker.get());
    plugin.calls=remote;
}
bool Guarded(void (*call)(void*), void* context, uint32_t* code) noexcept {
    try { call(context); return true; }
    catch (const std::system_error& error) { if (code) *code=error.code().value(); return false; }
    catch (...) { if (code) *code=EPROTO; return false; }
}
// The worker, never the app, maps plugin images. A closed connection is
// reported through Host::Failed, including faults on a plugin's own threads.
}

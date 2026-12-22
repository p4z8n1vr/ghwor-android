// Read-only storage diagnostic. No XEX parsing, decoding or execution.
#include <android/log.h>
#include <SDL3/SDL.h>
#include <rex/init.h>
#include <rex/filesystem/file_system_factory.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace rex;
using namespace rex::filesystem;
void Check(bool ok,const char* why) {
    if(!ok) throw std::runtime_error(why);
}
template<class T> void RequireResult(const Result<T>& result,const char* why) {
    if(!result) throw std::runtime_error(std::string(why)+": "+result.error().message);
}
unsigned long long Num(u64 v) { return static_cast<unsigned long long>(v); }

void ReadExact(IFile& file,std::span<u8> buffer,u64 offset) {
    auto r=file.Read(buffer,offset);
    RequireResult(r,"ISO file read");
    if(*r!=buffer.size()) throw std::runtime_error("ISO short read");
}

void VerifyXexHeader(IFileSystem& fs,const std::string& root) {
    auto opened=fs.Open(root+"\\default.xex",{.require_file=true});
    RequireResult(opened,"ISO default.xex open");
    const u64 size=opened->file->GetInfo().size;
    Check(size>=4,"ISO executable header truncated");
    std::array<u8,4> magic{};
    ReadExact(*opened->file,magic,0);
    Check(magic[0]=='X' && magic[1]=='E' && magic[2]=='X' &&
          (magic[3]=='1' || magic[3]=='2'),"ISO default.xex has invalid XEX magic");
    // Read at most 1 MiB to verify accessibility. Never export or execute it.
    std::vector<u8> sample(static_cast<size_t>(std::min<u64>(size,1024*1024)));
    ReadExact(*opened->file,sample,0);
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS ISO XEX header=XEX%c bytes=%llu sample_read=%zu (read only)",
        char(magic[3]),Num(size),sample.size());
}

struct Scan {
    u64 files=0, dirs=0, total=0, largest_size=0;
    std::string largest_path;
};
void Walk(IFileSystem& fs,const std::string& path,Scan& scan,unsigned depth) {
    Check(depth<=128,"ISO directory tree exceeded depth limit");
    auto list=fs.List(path,"");
    RequireResult(list,"ISO directory listing");
    while(auto item=(*list)->Next()) {
        if(item->name=="." || item->name=="..") continue;
        Check(!item->name.empty() && item->name.find_first_of("\\/:")==std::string::npos,
              "ISO invalid directory entry");
        Check(scan.files+scan.dirs<100000,"ISO directory tree exceeded entry limit");
        const auto child=path+"\\"+item->name;
        if(rex::HasFlags(item->attributes,FileAttributes::kDirectory)) {
            ++scan.dirs;
            Walk(fs,child,scan,depth+1);
        } else {
            ++scan.files;
            scan.total+=item->size;
            if(item->size>scan.largest_size) {
                scan.largest_size=item->size;
                scan.largest_path=child;
            }
        }
    }
}

void ProbeStreaming(IFileSystem& fs,const Scan& scan) {
    Check(scan.largest_size>0,"ISO has no nonempty files");
    auto opened=fs.Open(scan.largest_path,{.require_file=true});
    RequireResult(opened,"ISO streaming open");
    auto& file=*opened->file;
    const u64 size=file.GetInfo().size;
    Check(size==scan.largest_size,"ISO streaming file size changed");
    constexpr size_t chunk=1024*1024;
    const u64 target=std::min<u64>(size,64ull*1024*1024);
    std::vector<u8> buffer(chunk);
    const auto start=std::chrono::steady_clock::now();
    for(u64 offset=0;offset<target;) {
        const auto len=static_cast<size_t>(std::min<u64>(chunk,target-offset));
        ReadExact(file,std::span<u8>(buffer.data(),len),offset);
        offset+=len;
    }
    const double seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS ISO STREAM sequential_bytes=%llu file_bytes=%llu elapsed_ms=%.2f MiB_s=%.2f",
        Num(target),Num(size),seconds*1000.0,double(target)/1048576.0/std::max(seconds,1e-9));
    const size_t n=static_cast<size_t>(std::min<u64>(size,65536));
    std::vector<u8> a(n),b(n);
    const std::array<u64,3> offsets{0,(size-n)/2,size-n};
    for(const u64 offset:offsets) {
        ReadExact(file,a,offset);
        ReadExact(file,b,offset);
        Check(a==b,"ISO repeated random reads differ");
    }
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS ISO STREAM random_reads=6 sample_bytes=%zu last_offset=%llu",
        n,Num(size-n));
}
} // namespace

// The mode is opt-in by a path file in the app's external files directory.
// Without it, the existing runtime regression test runs normally.
bool RunIsoDiagnosticIfConfigured() {
    const char* external=SDL_GetAndroidExternalStoragePath();
    if(!external) return false;
    const auto config=std::filesystem::path(external)/"iso-path.txt";
    if(!std::filesystem::exists(config)) return false;
    std::ifstream in(config);
    std::string path;
    Check(bool(std::getline(in,path)),"ISO path configuration is unreadable");
    if(!path.empty() && path.back()=='\r') path.pop_back();
    Check(!path.empty() && path.front()=='/',"ISO path must be an absolute path");
    std::error_code ec;
    Check(std::filesystem::is_regular_file(path,ec) && !ec,
          "ISO file inaccessible: check path and Android storage permission");
    const u64 bytes=std::filesystem::file_size(path,ec);
    Check(!ec && bytes>0,"ISO file size unavailable");
    auto* factory=AppInterfaces::Get<IFileSystemFactory>();
    Check(factory!=nullptr,"ISO filesystem factory unavailable");
    auto fs=factory->Create();
    Check(bool(fs),"ISO filesystem create failed");
    MountEntry mount{};
    mount.path="\\Device\\IsoProbe";
    mount.type=ProviderType::kDiscImage;
    mount.source=std::filesystem::path(path);
    mount.flags=MountFlags::kNone;
    RequireResult(fs->Mount(mount),"ISO GDFX read-only mount");
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS ISO MOUNT GDFX image_bytes=%llu read_only=1",Num(bytes));
    Scan scan;
    Walk(*fs,mount.path,scan,0);
    Check(scan.files>0,"ISO empty filesystem");
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS ISO VFS files=%llu directories=%llu total_file_bytes=%llu largest_file_bytes=%llu",
        Num(scan.files),Num(scan.dirs),Num(scan.total),Num(scan.largest_size));
    VerifyXexHeader(*fs,mount.path);
    ProbeStreaming(*fs,scan);
    RequireResult(fs->Unmount(mount.path),"ISO read-only unmount");
    __android_log_print(ANDROID_LOG_INFO,"GHWOR","ALL PASS ISO read-only diagnostic; no executable launched");
    return true;
}

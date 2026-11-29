#include "config_store.h"
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
namespace plugindb {
namespace {
struct Fd { int n; ~Fd(){ if(n>=0)::close(n); } };
int parent(const std::filesystem::path& path) {
    if (!path.is_absolute() || path.filename().empty()) return -1;
    Fd dir{::open("/", O_RDONLY|O_DIRECTORY|O_CLOEXEC)};
    for (const auto& p : path.parent_path().relative_path()) {
        if (p == "." || p == "..") return -1;
        int next = ::openat(dir.n,p.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(next<0)return -1; ::close(dir.n); dir.n=next;
    }
    struct stat st{};
    if (::fstat(dir.n,&st) || st.st_uid!=::geteuid() || (st.st_mode&0022)) return -1;
    int result=dir.n;dir.n=-1;return result;
}
bool safe(int fd) { struct stat s{};return fd>=0&&!::fstat(fd,&s)&&S_ISREG(s.st_mode)&&s.st_nlink==1&&s.st_uid==::geteuid()&&(s.st_mode&0077)==0&&s.st_size>=0&&s.st_size<=256*1024; }
}
bool readPrivateConfig(const std::string& path,std::string& json,std::string& error) {
    const std::filesystem::path p(path);Fd dir{parent(p)};
    if(dir.n<0){error="private config directory rejected";return false;}
    Fd f{::openat(dir.n,p.filename().c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK)};
    if(!safe(f.n)){error="config must be host-owned private regular file";return false;}
    std::string bytes;char buf[8192];
    for(;;){ssize_t n=::read(f.n,buf,sizeof(buf));if(n<0&&errno==EINTR)continue;if(n<0||bytes.size()+(n>0?size_t(n):0)>256*1024){error="config read failed";return false;}if(!n)break;bytes.append(buf,size_t(n));}
    json=std::move(bytes);error.clear();return true;
}
bool replacePrivateConfig(const std::string& path,const std::string& json,std::string& error) {
    if(json.size()>256*1024){error="config exceeds size limit";return false;}
    const std::filesystem::path p(path);Fd dir{parent(p)};
    if(dir.n<0){error="private config directory rejected";return false;}
    Fd original{::openat(dir.n,p.filename().c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK)};
    if(!safe(original.n)){error="existing private config rejected";return false;}
    const auto temp="."+p.filename().string()+".pending-"+std::to_string(::getpid());
    Fd f{::openat(dir.n,temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600)};
    if(f.n<0){error="config staging busy or unavailable";return false;}
    size_t done=0;bool ok=true;
    while(done<json.size()){ssize_t n=::write(f.n,json.data()+done,json.size()-done);if(n<0&&errno==EINTR)continue;if(n<=0){ok=false;break;}done+=size_t(n);}
    ok=ok&&::fsync(f.n)==0;
    if(ok)ok=::renameat(dir.n,temp.c_str(),dir.n,p.filename().c_str())==0;
    if(!ok){::unlinkat(dir.n,temp.c_str(),0);error="config replacement failed";return false;}
    if(::fsync(dir.n)!=0){error="config replaced but directory durability unknown";return false;}
    error.clear();return true;
}
}

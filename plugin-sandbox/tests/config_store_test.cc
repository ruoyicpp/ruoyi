#include "../database/config_store.h"
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
int main() {
    char pattern[]="/tmp/plugin-config-store-XXXXXX";char* p=mkdtemp(pattern);if(!p)return 1;
    std::filesystem::path root(p), file=root/"database.json";
    {std::ofstream f(file);f<<"old";}chmod(file.c_str(),0600);
    std::string data,error;
    bool ok=plugindb::readPrivateConfig(file.string(),data,error)&&data=="old" &&
        plugindb::replacePrivateConfig(file.string(),"new",error)&&
        plugindb::readPrivateConfig(file.string(),data,error)&&data=="new";
    chmod(file.c_str(),0644);
    ok=ok&&!plugindb::replacePrivateConfig(file.string(),"bad",error);
    chmod(file.c_str(),0600);
    std::filesystem::create_symlink(file,root/"link");
    ok=ok&&!plugindb::readPrivateConfig((root/"link").string(),data,error);
    std::filesystem::remove_all(root);return ok?0:1;
}

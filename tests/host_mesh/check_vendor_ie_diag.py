"""Exercise the actual optional wrapper with concurrent calls and an opaque IE."""

from pathlib import Path
import shutil
import subprocess  # nosec B404: compile and execute the checked-in wrapper fixture without a shell.
import tempfile


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "firmware/components/katmed_mesh/katmed_mesh_idf.cpp"
PREFIX = r'''
#include <atomic>
#include <cassert>
#include <cstring>
#include <thread>
#include <vector>
using esp_err_t=int;using wifi_vendor_ie_type_t=int;using wifi_vendor_ie_id_t=int;
static const unsigned char opaque[]={0x51,0x24,0x9a,0x87};
static std::atomic<unsigned> real_calls{0}, logs{0}, start_logs{0};
extern "C" esp_err_t __real_esp_wifi_set_vendor_ie(bool enable,int type,int idx,const void* p){
 assert(!enable && type==2 && idx==1 && p==opaque);
 real_calls.fetch_add(1);return -1234567;
}
static void record(const char* tag,const char* fmt,void* pc,unsigned enable,unsigned type,unsigned idx,int rc){
 assert(!std::strcmp(tag,"katmed_vendor_ie"));
 assert(!std::strcmp(fmt,"pc=%p enable=%u type=%u slot=%u rc=%d"));
 assert(pc && !enable && type==2 && idx==1 && rc==-1234567);logs.fetch_add(1);
}
static void record(const char* tag,const char* fmt,unsigned ignore,unsigned without,unsigned leaf,unsigned nodes){
 assert(!std::strcmp(tag,"katmed_vendor_ie"));
 assert(!std::strcmp(fmt,"start ignore_router=%u without_wifi=%u leaf=%u max_nodes=%u"));
 assert(ignore==1 && without==1 && leaf==0 && nodes==8);start_logs.fetch_add(1);
}
#define ESP_LOGI(...) record(__VA_ARGS__)
'''
SUFFIX = r'''
int main(){
 std::vector<std::thread> threads;
 std::atomic<unsigned> ready{0};std::atomic<bool> go{false};
 for(int t=0;t<8;++t)threads.emplace_back([&]{
  ready.fetch_add(1);
  while(!go.load())std::this_thread::yield();
  for(int i=0;i<1000;++i){
   assert(__wrap_esp_wifi_set_vendor_ie(false,2,1,opaque)==-1234567);
   sample_start();
  }
 });
 while(ready.load()!=8)std::this_thread::yield();
 go.store(true);
 for(auto& t:threads)t.join();
 assert(real_calls.load()==8000 && logs.load()==32 && vendor_ie_samples.load()==32);
 for(int i=0;i<1000;++i)assert(__wrap_esp_wifi_set_vendor_ie(false,2,1,opaque)==-1234567);
 assert(real_calls.load()==9000 && logs.load()==32 && vendor_ie_samples.load()==32);
 assert(start_logs.load()==1);
}
'''


def main():
    blocks = SOURCE.read_text().split("#if KATMED_VENDOR_IE_DIAG")[1:]
    if len(blocks) != 2:
        raise RuntimeError("Expected the wrapper and start-parameter diagnostic blocks")
    compiler = shutil.which("c++")
    if compiler is None:
        raise RuntimeError("The host fixture requires an installed C++ compiler")
    compiler = str(Path(compiler).resolve(strict=True))
    wrapper, start = (block.split("#endif", 1)[0] for block in blocks)
    start = (
        "void sample_start(){ struct {bool join_mesh_ignore_router_status;"
        "bool join_mesh_without_configured_wifi;bool leaf_node;unsigned max_node_number;}"
        "config{true,true,false,8};\n" + start + "\n}\n"
    )
    with tempfile.TemporaryDirectory(prefix="katmed-vendor-ie-") as temporary:
        source = Path(temporary) / "check.cpp"
        binary = Path(temporary).resolve() / "check"
        source.write_text(PREFIX + wrapper + start + SUFFIX)
        subprocess.run([  # nosec B603: resolved compiler, fixed flags, repository-owned fixture, no shell.
            compiler, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
            str(source), "-o", str(binary),
        ], check=True)
        subprocess.run([str(binary)], check=True)  # nosec B603: execute only the fixture just built in private scratch.


if __name__ == "__main__":
    main()

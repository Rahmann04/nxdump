#include <jni.h>
#include <string>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include "cpk/cpk.hpp"
namespace {
std::string fromJString(JNIEnv* env,jstring v){if(!v)throw std::runtime_error("Missing path");const char* p=env->GetStringUTFChars(v,nullptr);if(!p)throw std::runtime_error("Unable to read path");std::string s(p);env->ReleaseStringUTFChars(v,p);return s;}
void throwJava(JNIEnv* e,const std::exception& x){jclass c=e->FindClass("java/lang/IllegalStateException");if(c)e->ThrowNew(c,x.what());}
std::string esc(const std::string& v){std::string o;for(unsigned char c:v)switch(c){case '"':o+="\\\"";break;case '\\':o+="\\\\";break;case '\n':o+="\\n";break;case '\r':o+="\\r";break;case '\t':o+="\\t";break;default:if(c<32){const char*h="0123456789abcdef";o+="\\u00";o+=h[c>>4];o+=h[c&15];}else o+=char(c);}return o;}
void safe(const std::string& n){if(n.empty()||n[0]=='/'||n[0]=='\\'||n.find(':')!=std::string::npos||n.find('\\')!=std::string::npos)throw std::runtime_error("Unsafe path in CPK archive");std::filesystem::path p(n);if(p.is_absolute()||p.has_root_name())throw std::runtime_error("Absolute path in CPK archive");for(const auto& x:p)if(x==".."||x=="."||x.empty())throw std::runtime_error("Path traversal in CPK archive");}
}
extern "C" JNIEXPORT jstring JNICALL Java_com_nxdump_CpkNative_list(JNIEnv*e,jobject,jstring p){try{cpk::Archive a(fromJString(e,p));std::string j="{\\"count\\":"+std::to_string(a.file_count())+",\\"mode\\":"+std::to_string((int)a.mode())+",\\"alignment\\":"+std::to_string(a.alignment())+",\\"version\\":\\""+esc(a.version())+"\\",\\"files\\":[";bool first=true;for(auto&f:a.files()){safe(f.full_path());if(!first)j+=",";first=false;j+="{\\"path\\":\\""+esc(f.full_path())+"\\",\\"size\\":"+std::to_string(f.extract_size)+",\\"storedSize\\":"+std::to_string(f.file_size)+",\\"compressed\\":"+(f.is_compressed()?"true":"false")+",\\"id\\":"+std::to_string(f.id)+"}";}j+="]}";return e->NewStringUTF(j.c_str());}catch(const std::exception&x){throwJava(e,x);return nullptr;}}
extern "C" JNIEXPORT void JNICALL Java_com_nxdump_CpkNative_extract(JNIEnv*e,jobject,jstring i,jstring o){try{cpk::Archive a(fromJString(e,i));for(auto&f:a.files())safe(f.full_path());a.extract_all(fromJString(e,o));}catch(const std::exception&x){throwJava(e,x);}}
extern "C" JNIEXPORT void JNICALL Java_com_nxdump_CpkNative_extractSelected(JNIEnv*e,jobject,jstring i,jstring o,jobjectArray names){
 try{
  cpk::Archive a(fromJString(e,i));
  const std::string root=fromJString(e,o);
  std::filesystem::create_directories(root);
  if(!names)throw std::runtime_error("No CPK entries selected");
  const jsize count=e->GetArrayLength(names);
  if(count<=0)throw std::runtime_error("Select at least one CPK entry");
  for(jsize n=0;n<count;n++){
   auto value=static_cast<jstring>(e->GetObjectArrayElement(names,n));
   if(!value)throw std::runtime_error("Invalid selected CPK entry");
   const std::string name=fromJString(e,value);
   e->DeleteLocalRef(value);
   safe(name);
   const auto* entry=a.find_file(name);
   if(!entry)throw std::runtime_error("CPK entry not found: "+name);
   const auto data=a.extract_file(*entry);
   const auto target=std::filesystem::path(root)/std::filesystem::path(name);
   std::filesystem::create_directories(target.parent_path());
   std::ofstream out(target,std::ios::binary);
   if(!out)throw std::runtime_error("Unable to create extracted CPK entry");
   out.write(reinterpret_cast<const char*>(data.data()),static_cast<std::streamsize>(data.size()));
   if(!out)throw std::runtime_error("Unable to write extracted CPK entry");
  }
 }catch(const std::exception&x){throwJava(e,x);}
}
extern "C" JNIEXPORT void JNICALL Java_com_nxdump_CpkNative_pack(JNIEnv*e,jobject,jstring i,jstring o,jboolean z){try{auto d=fromJString(e,i);if(!std::filesystem::is_directory(d))throw std::runtime_error("Source folder does not exist");cpk::Builder b(cpk::CpkMode::FileNames);b.set_compression(z==JNI_TRUE);b.add_directory(d);b.build(fromJString(e,o));}catch(const std::exception&x){throwJava(e,x);}}

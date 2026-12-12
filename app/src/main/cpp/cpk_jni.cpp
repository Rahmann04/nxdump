#include <jni.h>
#include <algorithm>
#include <string>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <limits>
#include "cpk/cpk.hpp"
namespace {
std::string fromJString(JNIEnv* env,jstring v){if(!v)throw std::runtime_error("Missing path");const char* p=env->GetStringUTFChars(v,nullptr);if(!p)throw std::runtime_error("Unable to read path");std::string s(p);env->ReleaseStringUTFChars(v,p);return s;}
void throwJava(JNIEnv* e,const std::exception& x){jclass c=e->FindClass("java/lang/IllegalStateException");if(c)e->ThrowNew(c,x.what());}
std::string esc(const std::string& v){std::string o;for(unsigned char c:v)switch(c){case '"':o+="\\\"";break;case '\\':o+="\\\\";break;case '\n':o+="\\n";break;case '\r':o+="\\r";break;case '\t':o+="\\t";break;default:if(c<32){const char*h="0123456789abcdef";o+="\\u00";o+=h[c>>4];o+=h[c&15];}else o+=char(c);}return o;}
void safe(const std::string& n){if(n.empty()||n[0]=='/'||n[0]=='\\'||n.find(':')!=std::string::npos||n.find('\\')!=std::string::npos)throw std::runtime_error("Unsafe path in CPK archive");std::filesystem::path p(n);if(p.is_absolute()||p.has_root_name())throw std::runtime_error("Absolute path in CPK archive");for(const auto& x:p)if(x==".."||x=="."||x.empty())throw std::runtime_error("Path traversal in CPK archive");}
}
static jstring listJson(JNIEnv* e, const cpk::Archive& a) { std::string j="{\"count\":"+std::to_string(a.file_count())+",\"mode\":"+std::to_string((int)a.mode())+",\"alignment\":"+std::to_string(a.alignment())+",\"version\":\""+esc(a.version())+"\",\"files\":["; bool first=true; for(const auto& f:a.files()){safe(f.full_path());if(!first)j+=",";first=false;j+="{\"path\":\""+esc(f.full_path())+"\",\"size\":"+std::to_string(f.extract_size)+",\"storedSize\":"+std::to_string(f.file_size)+",\"compressed\":"+(f.is_compressed()?"true":"false")+",\"id\":"+std::to_string(f.id)+"}";} j+="]}"; return e->NewStringUTF(j.c_str()); }
extern "C" JNIEXPORT jstring JNICALL Java_com_nxdump_CpkNative_list(JNIEnv*e,jobject,jstring p){try{cpk::Archive a(fromJString(e,p));return listJson(e,a);}catch(const std::exception&x){throwJava(e,x);return nullptr;}}
extern "C" JNIEXPORT jstring JNICALL Java_com_nxdump_CpkNative_listSource(JNIEnv* e,jobject,jobject source){try{
 if(!source)throw std::runtime_error("Missing CPK source");
 jclass cls=e->GetObjectClass(source); jmethodID sizeMethod=e->GetMethodID(cls,"size","()J"); jmethodID readMethod=e->GetMethodID(cls,"read","(J[BII)V");
 if(!sizeMethod||!readMethod)throw std::runtime_error("Unsupported random-access source");
 jlong total=e->CallLongMethod(source,sizeMethod); if(e->ExceptionCheck()||total<0){e->ExceptionClear();throw std::runtime_error("Unable to read CPK source size");}
 jobject src=e->NewGlobalRef(source);
 cpk::Archive a(static_cast<uint64_t>(total),[e,src,readMethod](uint64_t pos,uint8_t* out,size_t len){
  if(len>static_cast<size_t>(std::numeric_limits<jsize>::max()))throw std::runtime_error("CPK read is too large");
  jbyteArray bytes=e->NewByteArray(static_cast<jsize>(len)); if(!bytes)throw std::runtime_error("Unable to allocate CPK read buffer");
  e->CallVoidMethod(src,readMethod,static_cast<jlong>(pos),bytes,0,static_cast<jint>(len));
  if(e->ExceptionCheck()){e->ExceptionClear();e->DeleteLocalRef(bytes);throw std::runtime_error("Unable to read CPK source data");}
  e->GetByteArrayRegion(bytes,0,static_cast<jsize>(len),reinterpret_cast<jbyte*>(out)); e->DeleteLocalRef(bytes);
  if(e->ExceptionCheck()){e->ExceptionClear();throw std::runtime_error("Unable to copy CPK source data");}
 });
 e->DeleteGlobalRef(src); e->DeleteLocalRef(cls); return listJson(e,a);
 }catch(const std::exception&x){throwJava(e,x);return nullptr;}}
extern "C" JNIEXPORT void JNICALL Java_com_nxdump_CpkNative_extract(JNIEnv*e,jobject,jstring i,jstring o){try{cpk::Archive a(fromJString(e,i));for(auto&f:a.files())safe(f.full_path());a.extract_all(fromJString(e,o));}catch(const std::exception&x){throwJava(e,x);}}

extern "C" JNIEXPORT void JNICALL Java_com_nxdump_CpkNative_extractSelectedSource(
    JNIEnv* e, jobject, jobject source, jobjectArray names, jobject sink, jstring prefix) {
    jobject sourceRef = nullptr;
    try {
        if (!source || !names || !sink) throw std::runtime_error("Missing CPK extraction argument");
        jclass sourceClass = e->GetObjectClass(source);
        jmethodID sizeMethod = e->GetMethodID(sourceClass, "size", "()J");
        jmethodID readMethod = e->GetMethodID(sourceClass, "read", "(J[BII)V");
        if (!sizeMethod || !readMethod) throw std::runtime_error("Unsupported CPK source");
        const jlong total = e->CallLongMethod(source, sizeMethod);
        if (e->ExceptionCheck() || total < 0) { e->ExceptionClear(); throw std::runtime_error("Unable to read CPK source size"); }
        sourceRef = e->NewGlobalRef(source);
        cpk::Archive archive(static_cast<uint64_t>(total),
            [e, sourceRef, readMethod](uint64_t pos, uint8_t* out, size_t len) {
                if (len > static_cast<size_t>(std::numeric_limits<jsize>::max())) throw std::runtime_error("CPK read is too large");
                jbyteArray bytes = e->NewByteArray(static_cast<jsize>(len));
                if (!bytes) throw std::runtime_error("Unable to allocate CPK read buffer");
                e->CallVoidMethod(sourceRef, readMethod, static_cast<jlong>(pos), bytes, 0, static_cast<jint>(len));
                if (e->ExceptionCheck()) { e->ExceptionClear(); e->DeleteLocalRef(bytes); throw std::runtime_error("Unable to read CPK source data"); }
                e->GetByteArrayRegion(bytes, 0, static_cast<jsize>(len), reinterpret_cast<jbyte*>(out));
                e->DeleteLocalRef(bytes);
                if (e->ExceptionCheck()) { e->ExceptionClear(); throw std::runtime_error("Unable to copy CPK source data"); }
            });
        jclass sinkClass = e->GetObjectClass(sink);
        jmethodID openMethod = e->GetMethodID(sinkClass, "open", "(Ljava/lang/String;)Ljava/io/OutputStream;");
        jclass outputClass = e->FindClass("java/io/OutputStream");
        jmethodID writeMethod = e->GetMethodID(outputClass, "write", "([BII)V");
        jmethodID closeMethod = e->GetMethodID(outputClass, "close", "()V");
        if (!openMethod || !writeMethod || !closeMethod) throw std::runtime_error("Unsupported extraction destination");
        const std::string root = fromJString(e, prefix);
        const jsize count = e->GetArrayLength(names);
        if (count <= 0) throw std::runtime_error("Select at least one CPK entry");
        for (jsize n = 0; n < count; ++n) {
            auto value = static_cast<jstring>(e->GetObjectArrayElement(names, n));
            if (!value) throw std::runtime_error("Invalid selected CPK entry");
            const std::string name = fromJString(e, value);
            e->DeleteLocalRef(value);
            safe(name);
            const auto* entry = archive.find_file(name);
            if (!entry) throw std::runtime_error("CPK entry not found: " + name);
            const std::string relative = root.empty() ? name : root + "/" + name;
            jstring javaPath = e->NewStringUTF(relative.c_str());
            jobject output = e->CallObjectMethod(sink, openMethod, javaPath);
            e->DeleteLocalRef(javaPath);
            if (e->ExceptionCheck() || !output) { if (e->ExceptionCheck()) e->ExceptionClear(); throw std::runtime_error("Unable to create extracted CPK entry"); }
            try {
                archive.extract_file_to(*entry, [e, output, writeMethod](const uint8_t* data, size_t len) {
                    constexpr size_t maxChunk = 1024 * 1024;
                    for (size_t offset = 0; offset < len;) {
                        const size_t amount = std::min(maxChunk, len - offset);
                        jbyteArray bytes = e->NewByteArray(static_cast<jsize>(amount));
                        if (!bytes) throw std::runtime_error("Unable to allocate output buffer");
                        e->SetByteArrayRegion(bytes, 0, static_cast<jsize>(amount), reinterpret_cast<const jbyte*>(data + offset));
                        if (!e->ExceptionCheck()) e->CallVoidMethod(output, writeMethod, bytes, 0, static_cast<jint>(amount));
                        e->DeleteLocalRef(bytes);
                        if (e->ExceptionCheck()) { e->ExceptionClear(); throw std::runtime_error("Unable to write extracted CPK entry"); }
                        offset += amount;
                    }
                });
                e->CallVoidMethod(output, closeMethod);
                if (e->ExceptionCheck()) { e->ExceptionClear(); throw std::runtime_error("Unable to finish extracted CPK entry"); }
            } catch (...) {
                e->CallVoidMethod(output, closeMethod);
                if (e->ExceptionCheck()) e->ExceptionClear();
                e->DeleteLocalRef(output);
                throw;
            }
            e->DeleteLocalRef(output);
        }
        e->DeleteLocalRef(outputClass);
        e->DeleteLocalRef(sinkClass);
        e->DeleteLocalRef(sourceClass);
        e->DeleteGlobalRef(sourceRef);
        sourceRef = nullptr;
    } catch (const std::exception& x) {
        if (sourceRef) e->DeleteGlobalRef(sourceRef);
        throwJava(e, x);
    }
}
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

#include "../index.hpp"
#include <jni.h>
#include <memory>

namespace {
struct Image {
    const std::string bytes;
    const liukai::Index index;
    explicit Image(std::string data): bytes(std::move(data)), index(bytes) {}
};
const liukai::Section& mode(jlong handle, jint id) {
    return reinterpret_cast<const Image*>(handle)->index[id];
}
void error(JNIEnv* env, const char* type, const char* message) {
    if (!env->ExceptionCheck()) {
        if (auto cls=env->FindClass(type)) env->ThrowNew(cls,message);
    }
}
std::string_view key(JNIEnv* env,jstring input,char (&ascii)[4]) {
    if (!input) {
        error(env,"java/lang/NullPointerException","Missing lookup key");
        return {};
    }
    const jsize n=env->GetStringLength(input);
    if (n>4) return {};
    jchar chars[4];
    env->GetStringRegion(input,0,n,chars);
    for (jsize i=0;i<n;++i) {
        if (chars[i]>127) return {};
        ascii[i]=static_cast<char>(chars[i]);
    }
    return {ascii,static_cast<size_t>(n)};
}
} // namespace

#define JNI_METHOD(name) Java_com_hamanpaul_liukai_decoder_NativeIndex_##name
extern "C" {
JNIEXPORT jlong JNICALL JNI_METHOD(open)(JNIEnv* env,jclass,jbyteArray data) {
    try {
        std::string bytes(env->GetArrayLength(data),'\0');
        env->GetByteArrayRegion(data,0,static_cast<jsize>(bytes.size()),reinterpret_cast<jbyte*>(bytes.data()));
        if (env->ExceptionCheck()) return 0;
        return reinterpret_cast<jlong>(new Image(std::move(bytes)));
    } catch (const std::invalid_argument&) {
        error(env,"java/lang/IllegalArgumentException","Invalid lookup image");
    } catch (...) {
        error(env,"java/lang/OutOfMemoryError","Cannot allocate lookup image");
    }
    return 0;
}
JNIEXPORT void JNICALL JNI_METHOD(release)(JNIEnv*,jclass,jlong handle) {
    delete reinterpret_cast<Image*>(handle);
}
JNIEXPORT jintArray JNICALL JNI_METHOD(lookup)(JNIEnv* env,jclass,jlong handle,jint id,jstring input) {
    char ascii[4];
    const auto& s=mode(handle,id);
    auto range=s.exact(key(env,input,ascii));
    if (env->ExceptionCheck()) return nullptr;
    auto out=env->NewIntArray(static_cast<jsize>(range.size()));
    if (!out) return nullptr;
    for (liukai::Row i=0;i<range.size();) {
        jint buffer[32];
        const auto count=std::min<liukai::Row>(32,range.size()-i);
        for (liukai::Row j=0;j<count;++j) buffer[j]=s.text(range.first+i+j);
        env->SetIntArrayRegion(out,i,count,buffer);
        if (env->ExceptionCheck()) return nullptr;
        i+=count;
    }
    return out;
}
JNIEXPORT jint JNICALL JNI_METHOD(next)(JNIEnv* env,jclass,jlong handle,jint id,jstring input) {
    char ascii[4];
    auto prefix=key(env,input,ascii);
    if (env->ExceptionCheck() || (prefix.empty() && env->GetStringLength(input))) return 0;
    return static_cast<jint>(mode(handle,id).next(prefix));
}
JNIEXPORT jobjectArray JNICALL JNI_METHOD(reverse)(JNIEnv* env,jclass,jlong handle,jint id,jint scalar) {
    const auto& s=mode(handle,id);
    auto range=s.reverse(scalar);
    auto cls=env->FindClass("java/lang/String");
    if (!cls) return nullptr;
    auto out=env->NewObjectArray(range.size(),cls,nullptr);
    if (!out) return nullptr;
    try {
        for (auto i=range.first;i<range.end;++i) {
            // Keys are restricted to ASCII, including in supplementary-plane queries.
            auto str=env->NewStringUTF(s.code(s.reverse_row(i)).c_str());
            if (!str) return nullptr;
            env->SetObjectArrayElement(out,i-range.first,str);
            env->DeleteLocalRef(str);
            if (env->ExceptionCheck()) return nullptr;
        }
    } catch (...) {
        error(env,"java/lang/OutOfMemoryError","Cannot allocate reverse results");
        return nullptr;
    }
    return out;
}
}

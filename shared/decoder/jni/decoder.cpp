#include "../layers.hpp"
#include <jni.h>
#include <cstdlib>
#include <memory>
#include <new>

namespace {
using liukai::Index;
using Buffer = std::unique_ptr<void,decltype(&std::free)>;
struct Images {
    Index base;
    std::optional<Index> extra;
};
liukai::Layers mode(jlong handle, jint id, bool primary=false) {
    // NativeIndex.checked validates id before every call.
    static const liukai::Section empty{};
    const auto* images=reinterpret_cast<const Images*>(handle);
    auto section=images->base.find(id);
    return liukai::Layers(section ? *section : empty,
                          !primary && images->extra ? images->extra->find(id) : nullptr);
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
JNIEXPORT jstring JNICALL JNI_METHOD(symbols)(JNIEnv* env,jclass) {
    return env->NewStringUTF(liukai::alphabet.data());
}
JNIEXPORT jlong JNICALL JNI_METHOD(metadata)(JNIEnv*,jclass,jlong handle,jint id) {
    const auto& s=mode(handle,id);
    return (jlong(s.max_length())<<32)|s.alphabet_mask();
}
JNIEXPORT jint JNICALL JNI_METHOD(frequency)(JNIEnv*,jclass,jlong handle,jint id,jint scalar) {
    const auto& s=mode(handle,id);
    auto range=s.reverse(scalar);
    liukai::Row weight=0;
    for (auto i=range.first;i<range.end;++i)
        weight=std::max(weight,s.frequency(s.reverse_row(i)));
    return static_cast<jint>(weight);
}
JNIEXPORT jlongArray JNICALL JNI_METHOD(matches)(JNIEnv* env,jclass,jlong handle,jint id,jstring input,jint limit) {
    const auto& s=mode(handle,id);
    if (limit<=0 || !s.size()) return env->NewLongArray(0);
    const auto capacity=std::min<liukai::Row>(s.size(),limit);
    Buffer buffer(std::malloc(capacity*sizeof(jlong)),std::free);
    if (!buffer) {
        error(env,"java/lang/OutOfMemoryError","Cannot allocate wildcard results");
        return nullptr;
    }
    const auto length=env->GetStringUTFLength(input);
    auto pattern=env->GetStringUTFChars(input,nullptr);
    if (!pattern) return nullptr;
    auto values=static_cast<jlong*>(buffer.get());
    jsize count=0;
    s.wildcard_shortest({pattern,static_cast<std::size_t>(length)},capacity,[&](auto row,auto key){
        values[count++]=(jlong(s.text(row))<<32)|key;
    });
    env->ReleaseStringUTFChars(input,pattern);
    auto result=env->NewLongArray(count);
    if (result && count) env->SetLongArrayRegion(result,0,count,values);
    return result;
}
JNIEXPORT jlong JNICALL JNI_METHOD(open)(JNIEnv* env,jclass,jbyteArray data,jbyteArray overflow) {
    const auto n=env->GetArrayLength(data);
    // The view and backing bytes share one allocation. jsize is signed 32-bit.
    auto m=overflow ? env->GetArrayLength(overflow) : 0;
    if (m>7*1024*1024) m=0;
    Buffer storage(std::malloc(sizeof(Images)+n+m),std::free);
    if (!storage && m) {
        m=0;
        storage.reset(std::malloc(sizeof(Images)+n));
    }
    if (!storage) {
        error(env,"java/lang/OutOfMemoryError","Cannot allocate lookup image");
        return 0;
    }
    auto bytes=static_cast<jbyte*>(storage.get())+sizeof(Images);
    env->GetByteArrayRegion(data,0,n,bytes);
    if (env->ExceptionCheck()) return 0;
    auto index=Index::parse(std::string_view(reinterpret_cast<const char*>(bytes),n));
    if (!index) {
        error(env,"java/lang/IllegalArgumentException","Invalid lookup image");
        return 0;
    }
    std::optional<Index> extra;
    if (m) {
        env->GetByteArrayRegion(overflow,0,m,bytes+n);
        if (env->ExceptionCheck()) return 0;
        extra=Index::parse_overflow(std::string_view(reinterpret_cast<const char*>(bytes+n),m));
    }
    auto image=new(storage.release()) Images{*index,extra};
    return reinterpret_cast<jlong>(image);
}
JNIEXPORT jboolean JNICALL JNI_METHOD(layered)(JNIEnv*,jclass,jlong handle) {
    return reinterpret_cast<const Images*>(handle)->extra.has_value();
}
JNIEXPORT void JNICALL JNI_METHOD(release)(JNIEnv*,jclass,jlong handle) {
    auto index=reinterpret_cast<Images*>(handle);
    index->~Images();
    std::free(index);
}
JNIEXPORT jintArray JNICALL JNI_METHOD(lookup)(JNIEnv* env,jclass,jlong handle,jint id,jstring input,jboolean primary) {
    char ascii[4];
    const auto s=mode(handle,id,primary);
    auto range=s.exact(key(env,input,ascii));
    if (env->ExceptionCheck()) return nullptr;
    auto out=env->NewIntArray(static_cast<jsize>(range.size()));
    if (!out) return nullptr;
    for (liukai::Row i=0;i<range.size();) {
        jint buffer[32];
        const auto count=std::min<liukai::Row>(32,range.size()-i);
        for (liukai::Row j=0;j<count;++j) buffer[j]=s.text(range[i+j]);
        env->SetIntArrayRegion(out,i,count,buffer);
        if (env->ExceptionCheck()) return nullptr;
        i+=count;
    }
    return out;
}
JNIEXPORT jint JNICALL JNI_METHOD(next)(JNIEnv* env,jclass,jlong handle,jint id,jstring input,jboolean primary) {
    char ascii[4];
    auto prefix=key(env,input,ascii);
    if (env->ExceptionCheck() || (prefix.empty() && env->GetStringLength(input))) return 0;
    return static_cast<jint>(mode(handle,id,primary).next(prefix));
}
JNIEXPORT jobjectArray JNICALL JNI_METHOD(reverse)(JNIEnv* env,jclass,jlong handle,jint id,jint scalar,jboolean primary) {
    const auto s=mode(handle,id,primary);
    auto range=s.reverse(scalar);
    auto cls=env->FindClass("java/lang/String");
    if (!cls) return nullptr;
    auto out=env->NewObjectArray(range.size(),cls,nullptr);
    if (!out) return nullptr;
    for (auto i=range.first;i<range.end;++i) {
        // Keys are restricted to ASCII, including in supplementary-plane queries.
        auto str=env->NewStringUTF(s.ascii_code(s.reverse_row(i)).data());
        if (!str) return nullptr;
        env->SetObjectArrayElement(out,i-range.first,str);
        env->DeleteLocalRef(str);
        if (env->ExceptionCheck()) return nullptr;
    }
    return out;
}
}

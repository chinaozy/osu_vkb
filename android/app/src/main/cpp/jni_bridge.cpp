#include <jni.h>
#include <string>

#include "transport.hpp"

namespace {
osuvkb::NativeEngine& engine() {
    static osuvkb::NativeEngine instance;
    return instance;
}
}  // namespace

extern "C" {

JNIEXPORT jint JNICALL
Java_com_osuvkb_client_NativeEngine_nativeOnTouch(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jint action_masked,
    jint pointer_id,
    jlong event_time_ns) {
    return engine().on_touch(action_masked, pointer_id, static_cast<uint64_t>(event_time_ns));
}

JNIEXPORT void JNICALL
Java_com_osuvkb_client_NativeEngine_nativeResetKeys(JNIEnv* /*env*/, jobject /*thiz*/) {
    engine().reset_keys();
}

JNIEXPORT void JNICALL
Java_com_osuvkb_client_NativeEngine_nativeSetDebounceUs(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong debounce_us) {
    engine().set_debounce_us(debounce_us > 0 ? static_cast<uint64_t>(debounce_us) : 0ULL);
}

JNIEXPORT jboolean JNICALL
Java_com_osuvkb_client_NativeEngine_nativeConnectTcp(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring host,
    jint port) {
    const char* raw = env->GetStringUTFChars(host, nullptr);
    std::string host_str = raw ? raw : "127.0.0.1";
    if (raw) env->ReleaseStringUTFChars(host, raw);
    return engine().connect_tcp(host_str, port) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_osuvkb_client_NativeEngine_nativeConnectUdp(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring host,
    jint port) {
    const char* raw = env->GetStringUTFChars(host, nullptr);
    std::string host_str = raw ? raw : "192.168.1.100";
    if (raw) env->ReleaseStringUTFChars(host, raw);
    return engine().connect_udp(host_str, port) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_osuvkb_client_NativeEngine_nativeAttachUsbFd(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jint fd) {
    return engine().attach_usb_fd(fd) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_osuvkb_client_NativeEngine_nativeDisconnect(JNIEnv* /*env*/, jobject /*thiz*/) {
    engine().disconnect();
}

JNIEXPORT void JNICALL
Java_com_osuvkb_client_NativeEngine_nativeGetStats(
    JNIEnv* env,
    jobject /*thiz*/,
    jlongArray out_array) {
    if (!out_array || env->GetArrayLength(out_array) < 6) return;
    int64_t stats[6]{};
    engine().get_stats(stats);
    jlong jstats[6];
    for (int i = 0; i < 6; ++i) {
        jstats[i] = static_cast<jlong>(stats[i]);
    }
    env->SetLongArrayRegion(out_array, 0, 6, jstats);
}

}  // extern "C"

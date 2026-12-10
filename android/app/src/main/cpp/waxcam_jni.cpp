#include <jni.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "camera_client.hpp"

namespace {

std::mutex g_mtx;
std::unique_ptr<CameraClient> g_client;
JavaVM* g_jvm = nullptr;
jobject g_listener = nullptr;
jmethodID g_on_frame_method = nullptr;

void notify_java_frame() {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!g_jvm || !g_listener || !g_on_frame_method) return;

    JNIEnv* env = nullptr;
    bool attached = false;
    jint res = g_jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (res == JNI_EDETACHED) {
        if (g_jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    } else if (res != JNI_OK || !env) {
        return;
    }

    env->CallVoidMethod(g_listener, g_on_frame_method);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }

    if (attached) {
        g_jvm->DetachCurrentThread();
    }
}

} // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    g_jvm = vm;
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT void JNICALL
Java_com_waxcam_app_NativeBridge_nativeStart(
    JNIEnv* env, jclass, jstring j_ip, jint stream_port, jint cmd_port, jobject listener) {
    const char* ip_c = env->GetStringUTFChars(j_ip, nullptr);
    std::string ip = ip_c ? ip_c : "192.168.0.10";
    if (ip_c) env->ReleaseStringUTFChars(j_ip, ip_c);

    std::unique_ptr<CameraClient> old_client;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_listener) {
            env->DeleteGlobalRef(g_listener);
            g_listener = nullptr;
            g_on_frame_method = nullptr;
        }
        if (listener) {
            jclass cls = env->GetObjectClass(listener);
            g_on_frame_method = env->GetMethodID(cls, "onFrameAvailable", "()V");
            if (g_on_frame_method) {
                g_listener = env->NewGlobalRef(listener);
            }
            env->DeleteLocalRef(cls);
        }
        old_client = std::move(g_client);
    }

    if (old_client) {
        old_client->stop();
    }

    auto next = std::make_unique<CameraClient>(ip, static_cast<uint16_t>(stream_port), static_cast<uint16_t>(cmd_port));
    next->start([]() { notify_java_frame(); }, false);

    std::lock_guard<std::mutex> lk(g_mtx);
    g_client = std::move(next);
}

extern "C" JNIEXPORT void JNICALL
Java_com_waxcam_app_NativeBridge_nativeStop(JNIEnv* env, jclass) {
    std::unique_ptr<CameraClient> to_stop;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        to_stop = std::move(g_client);
        if (g_listener) {
            env->DeleteGlobalRef(g_listener);
            g_listener = nullptr;
            g_on_frame_method = nullptr;
        }
    }
    if (to_stop) {
        to_stop->stop();
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_waxcam_app_NativeBridge_nativeCopyLatestFrame(JNIEnv* env, jclass, jlongArray out_seq_arr) {
    std::vector<uint8_t> jpeg;
    uint64_t seq = 0;

    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (!g_client || !g_client->copy_latest_frame(jpeg, seq)) {
            return nullptr;
        }
    }

    if (out_seq_arr && env->GetArrayLength(out_seq_arr) >= 1) {
        jlong s = static_cast<jlong>(seq);
        env->SetLongArrayRegion(out_seq_arr, 0, 1, &s);
    }

    jbyteArray arr = env->NewByteArray(static_cast<jsize>(jpeg.size()));
    if (!arr) return nullptr;
    env->SetByteArrayRegion(arr, 0, static_cast<jsize>(jpeg.size()), reinterpret_cast<const jbyte*>(jpeg.data()));
    return arr;
}

extern "C" JNIEXPORT jlongArray JNICALL
Java_com_waxcam_app_NativeBridge_nativeGetTelemetry(JNIEnv* env, jclass) {
    CameraTelemetry tel{};
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_client) {
            tel = g_client->get_telemetry();
        }
    }

    // [0]=connected(0/1), [1]=batteryPct(-1..100), [2]=charging(0/1), [3]=full(0/1),
    // [4]=fps*10, [5]=width, [6]=height, [7]=packetMode
    jlong vals[8] = {
        tel.connected ? 1L : 0L,
        static_cast<jlong>(tel.battery_percent),
        tel.charging ? 1L : 0L,
        tel.battery_full ? 1L : 0L,
        static_cast<jlong>(tel.fps * 10.0),
        static_cast<jlong>(tel.width),
        static_cast<jlong>(tel.height),
        static_cast<jlong>(tel.packet_mode),
    };

    jlongArray arr = env->NewLongArray(8);
    if (!arr) return nullptr;
    env->SetLongArrayRegion(arr, 0, 8, vals);
    return arr;
}

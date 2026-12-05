#include "platform.h"
#include <android/native_activity.h>
#include <jni.h>
#include <atomic>
#include <algorithm>
#include <charconv>
#include <climits>
#include "text.h"
namespace jy {
namespace http_detail {
bool valid_request(const HttpReq&, std::string&);
bool finish_headers(Resp&);
bool cancelled();
void set_cancel_action(std::function<void()>);
void clear_cancel_action();
}
namespace {
std::atomic<ANativeActivity*> activity{nullptr};
struct JniCall {
    ANativeActivity* owner = activity.load();
    JNIEnv* env = nullptr;
    jclass cls = nullptr;
    bool attached = false, frame = false;
    JniCall() {
        if (!owner || !owner->vm) return;
        if (owner->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
            if (owner->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) { env = nullptr; return; }
            attached = true;
        }
        if (env->PushLocalFrame(24) < 0) return;
        frame = true;
        auto activity_cls = env->GetObjectClass(owner->clazz);
        if (!activity_cls) return;
        auto get_loader = env->GetMethodID(activity_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
        if (!get_loader) return;
        auto loader = env->CallObjectMethod(owner->clazz, get_loader);
        if (!loader || env->ExceptionCheck()) return;
        auto loader_cls = env->GetObjectClass(loader);
        if (!loader_cls) return;
        auto load = env->GetMethodID(loader_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (!load) return;
        auto name = env->NewStringUTF("dev.aino.bridge.AinoNet");
        if (name) cls = static_cast<jclass>(env->CallObjectMethod(loader, load, name));
    }
    ~JniCall() {
        if (env && env->ExceptionCheck()) env->ExceptionClear();
        if (frame) env->PopLocalFrame(nullptr);
        if (attached) owner->vm->DetachCurrentThread();
    }
    bool ok() const { return env && cls && !env->ExceptionCheck(); }
    jmethodID method(const char* name, const char* signature) {
        return ok() ? env->GetStaticMethodID(cls, name, signature) : nullptr;
    }
    jstring text(const std::string& value) { // Java UTF-8 constructor handles supplementary characters.
        auto bytes = env->NewByteArray(jsize(value.size()));
        if (!bytes) return nullptr;
        env->SetByteArrayRegion(bytes, 0, jsize(value.size()), reinterpret_cast<const jbyte*>(value.data()));
        auto string_cls = env->FindClass("java/lang/String");
        if (!string_cls) return nullptr;
        auto init = env->GetMethodID(string_cls, "<init>", "([BLjava/lang/String;)V");
        auto charset = env->NewStringUTF("UTF-8");
        auto result = init && charset ? static_cast<jstring>(env->NewObject(string_cls, init, bytes, charset)) : nullptr;
        env->DeleteLocalRef(bytes); env->DeleteLocalRef(string_cls); env->DeleteLocalRef(charset);
        return result;
    }
    std::string string(jstring value) {
        if (!value) return {};
        auto string_cls = env->GetObjectClass(value);
        auto get = env->GetMethodID(string_cls, "getBytes", "(Ljava/lang/String;)[B");
        auto charset = env->NewStringUTF("UTF-8");
        auto bytes = get && charset ? static_cast<jbyteArray>(env->CallObjectMethod(value, get, charset)) : nullptr;
        std::string result;
        if (bytes && ok()) {
            const auto size = env->GetArrayLength(bytes);
            result.resize(size_t(size));
            env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(result.data()));
        }
        env->DeleteLocalRef(bytes); env->DeleteLocalRef(charset); env->DeleteLocalRef(string_cls);
        return result;
    }
    jobject request(const char* name, const char* signature, const std::string& url, int timeout, const std::string& ref) {
        if (!is_safe_http_url(url) || (!ref.empty() && !is_safe_http_url(ref))) return nullptr;
        auto mid = method(name, signature);
        if (!mid) return nullptr;
        auto a = text(url), b = text(ref);
        return a && b && ok() ? env->CallStaticObjectMethod(cls, mid, a, jint(timeout), b) : nullptr;
    }
};
bool context_action(const char* name, const std::string& url) {
    if (!is_safe_http_url(url)) return false;
    JniCall call;
    auto mid = call.method(name, "(Landroid/content/Context;Ljava/lang/String;)Z");
    if (!mid) return false;
    auto value = call.text(url);
    return value && call.ok() && call.env->CallStaticBooleanMethod(call.cls, mid, call.owner->clazz, value) == JNI_TRUE && call.ok();
}
} // namespace
void platform_init(void* handle) { activity.store(static_cast<ANativeActivity*>(handle)); }
Resp http_request(const HttpReq& req) {
    Resp response;
    response.final_url = req.url;
    if (!http_detail::valid_request(req, response.err)) return response;
    response.err = "Android HTTP bridge failed";
    if (req.body.size() > INT_MAX || req.headers.size() > 32768) return response;
    JniCall call;
    auto mid = call.method("request", "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[BIZZI)Ldev/aino/bridge/AinoNet$HttpResponse;");
    if (!mid) return response;
    auto* env = call.env;
    auto strings = env->FindClass("java/lang/String");
    auto pairs = strings ? env->NewObjectArray(jsize(req.headers.size() * 2), strings, nullptr) : nullptr;
    if (!pairs) return response;
    for (size_t i = 0; i < req.headers.size(); ++i) {
        auto key = call.text(req.headers[i].first), value = call.text(req.headers[i].second);
        if (!key || !value || !call.ok()) return response;
        env->SetObjectArrayElement(pairs, jsize(i * 2), key); env->SetObjectArrayElement(pairs, jsize(i * 2 + 1), value);
        env->DeleteLocalRef(key); env->DeleteLocalRef(value);
    }
    auto method = call.text(req.method), url = call.text(req.url);
    auto body = env->NewByteArray(jsize(req.body.size()));
    if (!method || !url || !body || !call.ok()) return response;
    env->SetByteArrayRegion(body, 0, jsize(req.body.size()), reinterpret_cast<const jbyte*>(req.body.data()));
    auto thread_cls = env->FindClass("java/lang/Thread");
    auto current = thread_cls ? env->GetStaticMethodID(thread_cls, "currentThread", "()Ljava/lang/Thread;") : nullptr;
    auto cancel = call.method("cancelRequest", "(Ljava/lang/Thread;)V");
    if (!current || !cancel) return response;
    struct CancelGuard {
        JNIEnv* env;
        jobject thread;
        jclass cls;
        ~CancelGuard() { http_detail::clear_cancel_action(); env->DeleteGlobalRef(thread); env->DeleteGlobalRef(cls); }
    } guard{env, env->NewGlobalRef(env->CallStaticObjectMethod(thread_cls, current)), static_cast<jclass>(env->NewGlobalRef(call.cls))};
    if (!guard.thread || !guard.cls || !call.ok()) return response;
    auto* vm = call.owner->vm;
    http_detail::set_cancel_action([vm, thread = guard.thread, cls = guard.cls, cancel] {
        JNIEnv* jni = nullptr;
        bool attached = vm->GetEnv(reinterpret_cast<void**>(&jni), JNI_VERSION_1_6) != JNI_OK;
        if (attached && vm->AttachCurrentThread(&jni, nullptr) != JNI_OK) return;
        jni->CallStaticVoidMethod(cls, cancel, thread);
        if (jni->ExceptionCheck()) jni->ExceptionClear();
        if (attached) vm->DetachCurrentThread();
    });
    auto result = env->CallStaticObjectMethod(call.cls, mid, method, url, pairs, body, jint(req.timeout_ms),
        jboolean(req.follow_redirects), jboolean(req.decode_gzip), jint(std::min<size_t>(req.max_bytes, INT_MAX)));
    if (!result || !call.ok()) return response;
    auto cls = env->GetObjectClass(result);
    if (!cls) return response;
    auto status = env->GetFieldID(cls, "status", "I"), length = env->GetFieldID(cls, "contentLength", "J");
    auto data_field = env->GetFieldID(cls, "body", "[B"), pairs_field = env->GetFieldID(cls, "headerPairs", "[Ljava/lang/String;");
    if (!status || !length || !data_field || !pairs_field || !call.ok()) return response;
    response.status = env->GetIntField(result, status); response.content_length = env->GetLongField(result, length);
    auto field_string = [&](const char* name) {
        auto field = env->GetFieldID(cls, name, "Ljava/lang/String;");
        auto value = field ? static_cast<jstring>(env->GetObjectField(result, field)) : nullptr;
        auto text = call.string(value); env->DeleteLocalRef(value); return text;
    };
    response.err = field_string("err"); response.final_url = field_string("finalUrl");
    response.location = field_string("location"); response.content_type = field_string("contentType");
    auto data = static_cast<jbyteArray>(env->GetObjectField(result, data_field));
    auto headers = static_cast<jobjectArray>(env->GetObjectField(result, pairs_field));
    if (data) {
        const auto size = env->GetArrayLength(data);
        if (size_t(size) > req.max_bytes) { response.err = "Response exceeds byte limit"; return response; }
        response.body.resize(size_t(size));
        env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(response.body.data()));
    }
    if (headers) {
        const auto size = env->GetArrayLength(headers);
        if (size > 65536 || size % 2) { response.err = "Invalid response headers"; return response; }
        for (jsize i = 0; i < size; i += 2) {
            auto key = static_cast<jstring>(env->GetObjectArrayElement(headers, i)), value = static_cast<jstring>(env->GetObjectArrayElement(headers, i + 1));
            response.headers.emplace_back(call.string(key), call.string(value));
            env->DeleteLocalRef(key); env->DeleteLocalRef(value);
        }
    }
    if (!call.ok()) { response.err = "Android HTTP bridge failed"; response.body.clear(); }
    else if (!http_detail::finish_headers(response)) response.body.clear();
    return response;
}
int http_stream(const HttpReq& req, const std::function<bool(const Resp&)>& on_headers,
                const std::function<bool(const uint8_t*, size_t)>& on_chunk, std::string* err) {
    if (err) err->clear();
    auto fail = [&](int status, const std::string& message) { if (err) *err = message; return status; };
    constexpr uint64_t block = 1u << 20;
    auto number = [](std::string_view text, uint64_t& value) {
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        return !text.empty() && parsed.ec == std::errc() && parsed.ptr == text.data() + text.size();
    };
    auto replace = [](HeaderList& headers, const std::string& name, const std::string& value) {
        headers.erase(std::remove_if(headers.begin(), headers.end(), [&](const auto& h) { return lower_ascii(h.first) == lower_ascii(name); }), headers.end());
        if (!value.empty()) headers.emplace_back(name, value);
    };
    // Java transfers finite ranges so media never becomes one full-file byte[].
    HttpReq part = req;
    bool ranged = req.method == "GET" && !req.decode_gzip;
    std::string range;
    for (const auto& h : req.headers) if (lower_ascii(h.first) == "range") range = h.second;
    uint64_t first = 0, last = UINT64_MAX, suffix = 0;
    if (ranged && !range.empty()) {
        auto text = std::string_view(range);
        const auto dash = text.find('-', 6);
        if (text.substr(0, 6) != "bytes=" || dash == text.npos) ranged = false;
        else if (dash == 6) { if (!number(text.substr(7), suffix) || !suffix || suffix > block) ranged = false; }
        else if (!number(text.substr(6, dash - 6), first) || (dash + 1 < text.size() && !number(text.substr(dash + 1), last)) || first > last) ranged = false;
    }
    if (ranged) {
        part.max_bytes = size_t(std::min<uint64_t>(block, req.max_bytes));
        if (!suffix) replace(part.headers, "Range", "bytes=" + std::to_string(first) + "-" + std::to_string(first + std::min(block - 1, last - first)));
    } else part.max_bytes = std::min<size_t>(part.max_bytes, 32u << 20);
    Resp response = http_request(part);
    if (!response.err.empty()) return fail(response.status, response.err);
    uint64_t start = 0, end = 0, total = 0;
    auto content_range = [&](const Resp& r) {
        const auto value = r.header("Content-Range"); const std::string_view text(value);
        const auto dash = text.find('-'), slash = text.find('/');
        return text.substr(0, 6) == "bytes " && dash != text.npos && slash != text.npos && dash < slash &&
            number(text.substr(6, dash - 6), start) && number(text.substr(dash + 1, slash - dash - 1), end) &&
            number(text.substr(slash + 1), total) && start <= end && end < total && r.body.size() == end - start + 1;
    };
    uint64_t wanted_end = 0, representation_size = 0;
    bool continuation = ranged && response.status == 206;
    if (continuation) {
        if (!content_range(response) || (!suffix && start != first)) return fail(response.status, "Invalid Content-Range");
        wanted_end = std::min(last, total - 1); representation_size = total;
        if (wanted_end < end || wanted_end - start + 1 > req.max_bytes) return fail(response.status, "Response exceeds byte limit");
        response.content_length = int64_t(wanted_end - start + 1);
        replace(response.headers, "Content-Length", std::to_string(response.content_length));
        replace(response.headers, "Content-Range", range.empty() ? "" : "bytes " + std::to_string(start) + "-" + std::to_string(wanted_end) + "/" + std::to_string(total));
        if (range.empty()) response.status = 200;
    }
    const int status = response.status;
    std::string body = std::move(response.body), etag = response.header("ETag"), modified = response.header("Last-Modified");
    if (on_headers && !on_headers(response)) return fail(status, "Request cancelled");
    for (;;) {
        for (size_t i = 0; i < body.size(); i += 65536)
            if (http_detail::cancelled() || (on_chunk && !on_chunk(reinterpret_cast<const uint8_t*>(body.data()) + i, std::min<size_t>(65536, body.size() - i)))) return fail(status, "Request cancelled");
        if (!continuation || end == wanted_end) return status;
        first = end + 1;
        replace(part.headers, "Range", "bytes=" + std::to_string(first) + "-" + std::to_string(first + std::min(block - 1, wanted_end - first)));
        if (!etag.empty() || !modified.empty()) replace(part.headers, "If-Range", etag.empty() ? modified : etag);
        response = http_request(part);
        if (!response.err.empty()) return fail(status, response.err);
        if (response.status != 206 || !content_range(response) || start != first || end > wanted_end || total != representation_size || (!etag.empty() && response.header("ETag") != etag)) return fail(status, "Media changed during transfer");
        body = std::move(response.body);
    }
}
Resp http_get_text(const std::string& url, int timeout_ms, const std::string& referer) {
    Resp response;
    response.err = "Android text bridge failed";
    JniCall call;
    auto result = call.request("getText", "(Ljava/lang/String;ILjava/lang/String;)Ldev/aino/bridge/AinoNet$TextResponse;", url, timeout_ms, referer);
    if (!result || !call.ok()) return response;
    auto* env = call.env;
    auto cls = env->GetObjectClass(result);
    if (!cls) return response;
    auto status = env->GetFieldID(cls, "status", "I");
    auto body = status ? env->GetFieldID(cls, "body", "[B") : nullptr;
    auto error = body ? env->GetFieldID(cls, "error", "Ljava/lang/String;") : nullptr;
    if (!error || !call.ok()) return response;
    response.status = env->GetIntField(result, status);
    auto bytes = static_cast<jbyteArray>(env->GetObjectField(result, body));
    auto message = static_cast<jstring>(env->GetObjectField(result, error));
    if (bytes) {
        const auto size = env->GetArrayLength(bytes);
        if (size > 128 * 1024 * 1024) return response;
        response.body.resize(size_t(size));
        env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(response.body.data()));
    }
    if (message) {
        const char* text = env->GetStringUTFChars(message, nullptr);
        if (text) { response.err = text; env->ReleaseStringUTFChars(message, text); }
    }
    if (!call.ok() || (response.body.empty() && response.err.empty())) response.err = "Empty/invalid bridge response";
    return response;
}
bool http_get_bytes(const std::string& url, std::vector<uint8_t>& out, int timeout_ms, const std::string& referer) {
    out.clear();
    JniCall call;
    auto bytes = static_cast<jbyteArray>(call.request("getBytes", "(Ljava/lang/String;ILjava/lang/String;)[B", url, timeout_ms, referer));
    if (!bytes || !call.ok()) return false;
    const auto size = call.env->GetArrayLength(bytes);
    if (size <= 0 || size > 24 * 1024 * 1024) return false;
    out.resize(size_t(size));
    call.env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(out.data()));
    if (!call.ok()) { out.clear(); return false; }
    return true;
}
static std::string fetch_prefix(const std::string& url, int timeout_ms, const std::string& referer) {
    JniCall call;
    auto bytes = static_cast<jbyteArray>(call.request("getPrefix", "(Ljava/lang/String;ILjava/lang/String;)[B", url, timeout_ms, referer));
    if (!bytes || !call.ok()) return {};
    const auto size = call.env->GetArrayLength(bytes);
    if (size <= 0 || size > 4096) return {};
    std::string prefix(size_t(size), '\0');
    call.env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(prefix.data()));
    return call.ok() ? prefix : std::string();
}
int probe_url(const std::string& url, int timeout_ms, const std::string& referer) {
    const std::string prefix = fetch_prefix(url, timeout_ms, referer);
    return prefix.empty() ? 0 : classify_probe_bytes(prefix);
}
bool url_reachable(const std::string& url, int timeout_ms, const std::string& referer) { return !fetch_prefix(url, timeout_ms, referer).empty(); }
bool decode_image(const std::vector<uint8_t>& bytes, int max_width, RawImage& out) {
    out = {};
    if (bytes.empty() || bytes.size() > 32u << 20) return false;
    JniCall call;
    auto mid = call.method("decodeImage", "([BI)[I");
    if (!mid) return false;
    auto input = call.env->NewByteArray(jsize(bytes.size()));
    if (!input) return false;
    call.env->SetByteArrayRegion(input, 0, jsize(bytes.size()), reinterpret_cast<const jbyte*>(bytes.data()));
    auto pixels = static_cast<jintArray>(call.env->CallStaticObjectMethod(call.cls, mid, input, jint(max_width)));
    if (!pixels || !call.ok()) return false;
    const auto size = call.env->GetArrayLength(pixels);
    if (size < 3) return false;
    jint dimensions[2];
    call.env->GetIntArrayRegion(pixels, 0, 2, dimensions);
    const int w = dimensions[0], h = dimensions[1];
    if (!call.ok() || !safe_image_size(w, h) || uint64_t(w) * h + 2 != uint64_t(size)) return false;
    std::vector<jint> argb(size_t(size - 2));
    call.env->GetIntArrayRegion(pixels, 2, size - 2, argb.data());
    if (!call.ok()) return false;
    out = {w, h, std::vector<uint8_t>(argb.size() * 4)};
    for (size_t i = 0; i < argb.size(); ++i) {
        out.rgba[i * 4] = uint8_t(argb[i] >> 16); out.rgba[i * 4 + 1] = uint8_t(argb[i] >> 8);
        out.rgba[i * 4 + 2] = uint8_t(argb[i]); out.rgba[i * 4 + 3] = uint8_t(argb[i] >> 24);
    }
    return true;
}
std::string launch_player(const std::string& url, const std::string&, const std::string&, const std::string&) {
    return context_action("openVideo", url) ? "系统播放器" : std::string();
}
bool open_external(const std::string& url) { return context_action("openUrl", url); }
std::string data_dir() {
    const auto* current = activity.load();
    return current && current->internalDataPath ? current->internalDataPath : "/data/local/tmp";
}
std::string detect_player_label(const std::string&) { return "系统播放器"; }
} // namespace jy

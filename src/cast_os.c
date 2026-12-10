// house: os
// The home cast's calls to the OS (kb c-world-app-os-files). WASAPI by its C interfaces, through
// each one's lpVtbl, as cpal 0.16 drove it: shared mode at the device's mix format, an event per
// period, and the time until the speaker taken as the frames being written. Off Windows there is
// no audio, and opening an output says so.
#include "cast_os.h"

#include "utils.h"

#include <stdatomic.h>
#include <string.h>

#ifdef _WIN32

#include <windows.h>
#include <winsock2.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

// The interfaces' and classes' ids, here so no uuid library is needed.
static const CLSID os_clsid_mm_device_enumerator = {
    0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const IID os_iid_mm_device_enumerator = {
    0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const IID os_iid_audio_client = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const IID os_iid_audio_render_client = {
    0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
static const IID os_iid_mm_notification_client = {
    0x7991EEC9, 0x7E89, 0x4D85, {0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0}};
static const IID os_iid_unknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const PROPERTYKEY os_friendly_name_key = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

// The wave format tags this program plays.
enum : WORD { OS_WAVE_PCM = 1, OS_WAVE_FLOAT = 3, OS_WAVE_EXTENSIBLE = 0xFFFE };
// STGM_READ, which the headers write as a lowercase-suffixed long.
enum : DWORD { OS_STGM_READ = 0 };
// How long the audio thread waits for the device before looking again.
enum : DWORD { OS_RENDER_WAIT_MS = 2000 };

// --- The clock and the socket ---------------------------------------------------------------------------

int64_t spt_cast_now_us(void) {
    static _Atomic int64_t base = -1;
    LARGE_INTEGER frequency, counter;
    (void)QueryPerformanceFrequency(&frequency);
    (void)QueryPerformanceCounter(&counter);
    int64_t f = frequency.QuadPart;
    int64_t c = counter.QuadPart;
    int64_t us = ((c / f) * 1000000) + ((c % f) * 1000000 / f);
    int64_t expected = -1;
    (void)atomic_compare_exchange_strong(&base, &expected, us);
    return us - atomic_load(&base);
}

void spt_cast_nodelay(struct platform_stream s) {
    BOOL on = TRUE;
    (void)setsockopt((SOCKET)s.socket, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, (int)sizeof on);
}

// --- Words ----------------------------------------------------------------------------------------------

static void os_narrow(struct buf *out, const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return;
    char *bytes = (char *)alloc_c_malloc(out->a, (size_t)n, ALLOC_SITE);
    (void)WideCharToMultiByte(CP_UTF8, 0, w, -1, bytes, n, nullptr, nullptr);
    buf_put(out, (str){bytes, (size_t)n - 1});
    alloc_c_free(out->a, bytes, ALLOC_SITE);
}

// Windows' words for hr, into err after what (when not empty).
static void os_hr_error(struct error *err, const char *what, HRESULT hr) {
    wchar_t words[512];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, (DWORD)hr, 0, words,
                             (DWORD)(sizeof words / sizeof words[0]), nullptr);
    while (n > 0 && (words[n - 1] == L'\r' || words[n - 1] == L'\n' || words[n - 1] == L' ' || words[n - 1] == L'.')) {
        n--;
    }
    words[n] = 0;
    struct buf text;
    buf_init(&text, alloc_heap());
    if (n > 0) {
        os_narrow(&text, words);
    } else {
        buf_format(&text, "error 0x%08lX", (unsigned long)hr);
    }
    if (what[0] != 0) {
        error_set(err, "%s: %.*s", what, (int)text.len, text.ptr);
    } else {
        error_set(err, "%.*s", (int)text.len, text.ptr);
    }
    buf_drop(&text);
}

// --- COM and the devices --------------------------------------------------------------------------------

// Joins this thread to COM's multithreaded apartment; whether os_com_leave must follow. A thread
// already in a single-threaded one keeps it.
static bool os_com_enter(void) { return SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }

static void os_com_leave(bool entered) {
    if (entered) CoUninitialize();
}

static HRESULT os_enumerator(IMMDeviceEnumerator **out) {
    return CoCreateInstance(&os_clsid_mm_device_enumerator, nullptr, CLSCTX_ALL, &os_iid_mm_device_enumerator,
                            (void **)out);
}

// The name Windows shows for the device, appended to out; false when it has none to give.
static bool os_friendly_name(IMMDevice *d, struct buf *out) {
    IPropertyStore *store = nullptr;
    if (FAILED(d->lpVtbl->OpenPropertyStore(d, OS_STGM_READ, &store))) return false;
    PROPVARIANT value;
    PropVariantInit(&value);
    HRESULT hr = store->lpVtbl->GetValue(store, &os_friendly_name_key, &value);
    store->lpVtbl->Release(store);
    bool named = SUCCEEDED(hr) && value.vt == VT_LPWSTR && value.pwszVal != nullptr;
    if (named) os_narrow(out, value.pwszVal);
    (void)PropVariantClear(&value);
    return named;
}

static bool os_default_name(void *ctx, struct buf *out) {
    (void)ctx;
    bool entered = os_com_enter();
    IMMDeviceEnumerator *e = nullptr;
    bool found = false;
    if (SUCCEEDED(os_enumerator(&e))) {
        IMMDevice *d = nullptr;
        if (SUCCEEDED(e->lpVtbl->GetDefaultAudioEndpoint(e, eRender, eConsole, &d))) {
            found = true;
            if (!os_friendly_name(d, out)) buf_put(out, STR("[unknown name]"));
            d->lpVtbl->Release(d);
        }
        e->lpVtbl->Release(e);
    }
    os_com_leave(entered);
    return found;
}

// Calls each(arg, device, name) for every active output, in Windows' order, until it says stop;
// the device is borrowed.
STATUS static enum status os_each_output(bool (*each)(void *arg, IMMDevice *d, str name), void *arg,
                                         struct error *err) {
    IMMDeviceEnumerator *e = nullptr;
    HRESULT hr = os_enumerator(&e);
    if (FAILED(hr)) {
        os_hr_error(err, "", hr);
        return status_failed;
    }
    IMMDeviceCollection *all = nullptr;
    hr = e->lpVtbl->EnumAudioEndpoints(e, eRender, DEVICE_STATE_ACTIVE, &all);
    e->lpVtbl->Release(e);
    if (FAILED(hr)) {
        os_hr_error(err, "", hr);
        return status_failed;
    }
    UINT count = 0;
    (void)all->lpVtbl->GetCount(all, &count);
    struct buf name;
    buf_init(&name, alloc_heap());
    bool going = true;
    for (UINT i = 0; going && i < count; i++) {
        IMMDevice *d = nullptr;
        if (FAILED(all->lpVtbl->Item(all, i, &d))) continue;
        buf_clear(&name);
        if (os_friendly_name(d, &name)) going = each(arg, d, buf_str(&name));
        d->lpVtbl->Release(d);
    }
    buf_drop(&name);
    all->lpVtbl->Release(all);
    return status_ok;
}

static bool os_list_one(void *arg, IMMDevice *d, str name) {
    (void)d;
    platform_buf_list_push(arg, name);
    return true;
}

STATUS static enum status os_names(void *ctx, struct platform_buf_list *out, struct error *err) {
    (void)ctx;
    bool entered = os_com_enter();
    enum status st = os_each_output(os_list_one, out, err);
    os_com_leave(entered);
    return st;
}

// --- An open output -------------------------------------------------------------------------------------

enum os_sample : uint8_t { os_sample_f32, os_sample_i16, os_sample_i32 };

enum os_step : uint8_t { os_step_opening, os_step_opened, os_step_failed, os_step_started, os_step_closing };

struct os_output {
    struct allocator *a;
    struct buf name;
    bool is_default;
    struct platform_thread *thread;
    struct platform_mutex lock;
    struct platform_cond changed;
    enum os_step step;
    struct error err;
    uint32_t rate;
    size_t channels;
    HANDLE stop;
    struct spt_cast_render render;
};

// The mix format's sample, when it is one this program writes.
static bool os_read_format(const WAVEFORMATEX *f, enum os_sample *out) {
    WORD tag = f->wFormatTag;
    if (tag == OS_WAVE_EXTENSIBLE && f->cbSize >= 22) {
        tag = (WORD)((const WAVEFORMATEXTENSIBLE *)(const void *)f)->SubFormat.Data1;
    }
    if (tag == OS_WAVE_FLOAT && f->wBitsPerSample == 32) {
        *out = os_sample_f32;
    } else if (tag == OS_WAVE_PCM && f->wBitsPerSample == 16) {
        *out = os_sample_i16;
    } else if (tag == OS_WAVE_PCM && f->wBitsPerSample == 32) {
        *out = os_sample_i32;
    } else {
        return false;
    }
    return true;
}

static void os_set_step(struct os_output *o, enum os_step step) {
    platform_mutex_lock(&o->lock);
    o->step = step;
    platform_cond_broadcast(&o->changed);
    platform_mutex_unlock(&o->lock);
}

struct os_finding {
    str name;
    IMMDevice *found;
};

static bool os_find_one(void *arg, IMMDevice *d, str name) {
    struct os_finding *f = arg;
    if (!str_eq(name, f->name)) return true;
    d->lpVtbl->AddRef(d);
    f->found = d;
    return false;
}

static float os_clamp(float v) { return v < -1.0F ? -1.0F : (v > 1.0F ? 1.0F : v); }

// The samples into the device's buffer, in its format.
static void os_write(BYTE *data, const float *v, size_t n, enum os_sample kind) {
    switch (kind) {
    case os_sample_f32:
        memcpy(data, v, n * sizeof(float));
        break;
    case os_sample_i16:
        for (size_t i = 0; i < n; i++) {
            int16_t s = (int16_t)(os_clamp(v[i]) * 32767.0F);
            memcpy(&data[i * sizeof s], &s, sizeof s);
        }
        break;
    case os_sample_i32:
        for (size_t i = 0; i < n; i++) {
            int32_t s = (int32_t)((double)os_clamp(v[i]) * 2147483647.0);
            memcpy(&data[i * sizeof s], &s, sizeof s);
        }
        break;
    }
}

// The time until frames written now reach the speaker, as cpal's output_timestamp took it: the
// frames being written, at the device's rate, through a Duration's nanoseconds.
static int64_t os_dac_us(UINT32 frames, uint32_t rate) {
    double secs = (double)frames / (double)rate;
    uint64_t whole = (uint64_t)secs;
    uint64_t nanos = (uint64_t)((secs - (double)whole) * 1000000000.0);
    return (int64_t)(((whole * 1000000000) + nanos) / 1000);
}

// Plays until stopped: each period, fills what the device has room for.
static void os_play(struct os_output *o, IAudioClient *client, IAudioRenderClient *writer, HANDLE ready,
                    UINT32 capacity, enum os_sample kind) {
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HRESULT hr = client->lpVtbl->Start(client);
    struct spt_cast_samples scratch;
    spt_cast_samples_init(&scratch, o->a);
    HANDLE waits[2] = {o->stop, ready};
    bool failed = FAILED(hr);
    while (!failed) {
        DWORD woke = WaitForMultipleObjects(2, waits, FALSE, OS_RENDER_WAIT_MS);
        if (woke == WAIT_OBJECT_0) break;
        if (woke != WAIT_OBJECT_0 + 1) continue;
        UINT32 padding = 0;
        hr = client->lpVtbl->GetCurrentPadding(client, &padding);
        if (FAILED(hr)) break;
        UINT32 frames = capacity - padding;
        if (frames == 0) continue;
        BYTE *data = nullptr;
        hr = writer->lpVtbl->GetBuffer(writer, frames, &data);
        if (FAILED(hr)) break;
        size_t n = (size_t)frames * o->channels;
        scratch.len = 0;
        spt_cast_samples_grow(&scratch, n);
        o->render.fill(o->render.ctx, scratch.items, frames, o->channels, os_dac_us(frames, o->rate));
        os_write(data, scratch.items, n, kind);
        hr = writer->lpVtbl->ReleaseBuffer(writer, frames, 0);
        if (FAILED(hr)) break;
    }
    spt_cast_samples_drop(&scratch);
    if (FAILED(hr)) {
        struct error err = {0};
        os_hr_error(&err, "", hr);
        spt_log(spt_log_warn, "Audio stream error on %.*s: %s", (int)o->name.len, o->name.ptr, err.text);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) o->render.lost(o->render.ctx);
        (void)WaitForSingleObject(o->stop, INFINITE);
    }
    (void)client->lpVtbl->Stop(client);
}

static void os_render_thread(void *arg) {
    struct os_output *o = arg;
    bool entered = os_com_enter();
    IMMDevice *device = nullptr;
    IAudioClient *client = nullptr;
    IAudioRenderClient *writer = nullptr;
    WAVEFORMATEX *mix = nullptr;
    HANDLE ready = nullptr;
    HRESULT hr = S_OK;
    UINT32 capacity = 0;
    enum os_sample kind = os_sample_f32;
    bool opened = false;
    if (o->is_default) {
        IMMDeviceEnumerator *e = nullptr;
        hr = os_enumerator(&e);
        if (SUCCEEDED(hr)) {
            hr = e->lpVtbl->GetDefaultAudioEndpoint(e, eRender, eConsole, &device);
            e->lpVtbl->Release(e);
        }
        if (FAILED(hr)) os_hr_error(&o->err, "", hr);
    } else {
        struct os_finding finding = {.name = buf_str(&o->name)};
        if (os_each_output(os_find_one, &finding, &o->err) == status_ok) {
            device = finding.found;
            if (device == nullptr) error_set(&o->err, "it isn't there any more");
        }
    }
    if (device != nullptr) {
        hr = device->lpVtbl->Activate(device, &os_iid_audio_client, CLSCTX_ALL, nullptr, (void **)&client);
        if (SUCCEEDED(hr)) hr = client->lpVtbl->GetMixFormat(client, &mix);
        if (FAILED(hr)) {
            os_hr_error(&o->err, "", hr);
        } else if (!os_read_format(mix, &kind)) {
            error_set(&o->err, "unsupported sample format");
        } else {
            ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0,
                                            mix, nullptr);
            if (SUCCEEDED(hr)) hr = client->lpVtbl->SetEventHandle(client, ready);
            if (SUCCEEDED(hr)) hr = client->lpVtbl->GetBufferSize(client, &capacity);
            if (SUCCEEDED(hr)) hr = client->lpVtbl->GetService(client, &os_iid_audio_render_client, (void **)&writer);
            if (FAILED(hr)) {
                os_hr_error(&o->err, "", hr);
            } else {
                opened = true;
                o->rate = (uint32_t)mix->nSamplesPerSec;
                o->channels = (size_t)mix->nChannels;
            }
        }
    }
    os_set_step(o, opened ? os_step_opened : os_step_failed);
    if (opened) {
        platform_mutex_lock(&o->lock);
        while (o->step == os_step_opened) platform_cond_wait(&o->changed, &o->lock);
        bool start = o->step == os_step_started;
        platform_mutex_unlock(&o->lock);
        if (start) os_play(o, client, writer, ready, capacity, kind);
    }
    if (writer != nullptr) writer->lpVtbl->Release(writer);
    if (client != nullptr) client->lpVtbl->Release(client);
    if (device != nullptr) device->lpVtbl->Release(device);
    if (mix != nullptr) CoTaskMemFree(mix);
    if (ready != nullptr) (void)CloseHandle(ready);
    os_com_leave(entered);
}

static void os_output_free(struct os_output *o) {
    if (o->thread != nullptr) platform_thread_join(o->thread);
    (void)CloseHandle(o->stop);
    platform_mutex_finish(&o->lock);
    buf_drop(&o->name);
    alloc_c_free(o->a, o, ALLOC_SITE);
}

STATUS static enum status os_open(void *ctx, str name, bool is_default, void **output, uint32_t *rate,
                                  size_t *channels, struct error *err) {
    struct allocator *a = ctx;
    struct os_output *o = (struct os_output *)alloc_c_malloc(a, sizeof(struct os_output), ALLOC_SITE);
    *o = (struct os_output){.a = a, .is_default = is_default, .stop = CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    buf_init(&o->name, a);
    buf_put(&o->name, name);
    platform_mutex_init(&o->lock);
    platform_cond_init(&o->changed);
    if (platform_thread_start(os_render_thread, o, 0, "cast-audio", &o->thread, err) != status_ok) {
        o->thread = nullptr;
        os_output_free(o);
        return status_failed;
    }
    platform_mutex_lock(&o->lock);
    while (o->step == os_step_opening) platform_cond_wait(&o->changed, &o->lock);
    bool opened = o->step == os_step_opened;
    platform_mutex_unlock(&o->lock);
    if (!opened) {
        *err = o->err;
        os_output_free(o);
        return status_failed;
    }
    *output = o;
    *rate = o->rate;
    *channels = o->channels;
    return status_ok;
}

STATUS static enum status os_start(void *ctx, void *output, struct spt_cast_render render, struct error *err) {
    (void)ctx;
    (void)err;
    struct os_output *o = output;
    o->render = render;
    os_set_step(o, os_step_started);
    return status_ok;
}

static void os_close(void *ctx, void *output) {
    (void)ctx;
    struct os_output *o = output;
    (void)SetEvent(o->stop);
    platform_mutex_lock(&o->lock);
    if (o->step == os_step_opened) o->step = os_step_closing;
    platform_cond_broadcast(&o->changed);
    platform_mutex_unlock(&o->lock);
    os_output_free(o);
}

// --- Windows' device notices ----------------------------------------------------------------------------

struct os_notifier {
    IMMNotificationClient iface; // first: Windows holds this
    struct spt_cast_device_notice notice;
    struct allocator *a;
    LONG refs;
};

static ULONG STDMETHODCALLTYPE os_notifier_add_ref(IMMNotificationClient *self) {
    struct os_notifier *n = (struct os_notifier *)(void *)self;
    return (ULONG)InterlockedIncrement(&n->refs);
}

static ULONG STDMETHODCALLTYPE os_notifier_release(IMMNotificationClient *self) {
    struct os_notifier *n = (struct os_notifier *)(void *)self;
    LONG left = InterlockedDecrement(&n->refs);
    if (left == 0) alloc_c_free(n->a, n, ALLOC_SITE);
    return (ULONG)left;
}

static HRESULT STDMETHODCALLTYPE os_notifier_query(IMMNotificationClient *self, REFIID iid, void **out) {
    if (IsEqualIID(iid, &os_iid_unknown) || IsEqualIID(iid, &os_iid_mm_notification_client)) {
        *out = self;
        (void)os_notifier_add_ref(self);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static void os_notifier_devices(IMMNotificationClient *self) {
    struct os_notifier *n = (struct os_notifier *)(void *)self;
    n->notice.changed(n->notice.ctx, false);
}

static HRESULT STDMETHODCALLTYPE os_notifier_state(IMMNotificationClient *self, LPCWSTR id, DWORD state) {
    (void)id;
    (void)state;
    os_notifier_devices(self);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE os_notifier_added(IMMNotificationClient *self, LPCWSTR id) {
    (void)id;
    os_notifier_devices(self);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE os_notifier_removed(IMMNotificationClient *self, LPCWSTR id) {
    (void)id;
    os_notifier_devices(self);
    return S_OK;
}

// cpal's default output is the console role's render device.
static HRESULT STDMETHODCALLTYPE os_notifier_default(IMMNotificationClient *self, EDataFlow flow, ERole role,
                                                     LPCWSTR id) {
    (void)id;
    struct os_notifier *n = (struct os_notifier *)(void *)self;
    if (flow == eRender && role == eConsole) n->notice.changed(n->notice.ctx, true);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE os_notifier_property(IMMNotificationClient *self, LPCWSTR id,
                                                      const PROPERTYKEY key) {
    (void)self;
    (void)id;
    (void)key;
    return S_OK;
}

static IMMNotificationClientVtbl os_notifier_vtbl = {
    .QueryInterface = os_notifier_query,
    .AddRef = os_notifier_add_ref,
    .Release = os_notifier_release,
    .OnDeviceStateChanged = os_notifier_state,
    .OnDeviceAdded = os_notifier_added,
    .OnDeviceRemoved = os_notifier_removed,
    .OnDefaultDeviceChanged = os_notifier_default,
    .OnPropertyValueChanged = os_notifier_property,
};

struct os_watch {
    struct allocator *a;
    bool entered;
    IMMDeviceEnumerator *enumerator;
    struct os_notifier *notifier;
};

static void *os_watch_devices(void *ctx, struct spt_cast_device_notice notice) {
    struct allocator *a = ctx;
    bool entered = os_com_enter();
    IMMDeviceEnumerator *e = nullptr;
    HRESULT hr = os_enumerator(&e);
    struct os_notifier *n = nullptr;
    if (SUCCEEDED(hr)) {
        n = (struct os_notifier *)alloc_c_malloc(a, sizeof(struct os_notifier), ALLOC_SITE);
        *n = (struct os_notifier){.iface = {.lpVtbl = &os_notifier_vtbl}, .notice = notice, .a = a, .refs = 1};
        hr = e->lpVtbl->RegisterEndpointNotificationCallback(e, &n->iface);
    }
    if (FAILED(hr)) {
        struct error err = {0};
        os_hr_error(&err, "", hr);
        spt_log(spt_log_warn, "Failed to watch for audio device changes: %s", err.text);
        if (n != nullptr) (void)os_notifier_release(&n->iface);
        if (e != nullptr) e->lpVtbl->Release(e);
        os_com_leave(entered);
        return nullptr;
    }
    struct os_watch *w = (struct os_watch *)alloc_c_malloc(a, sizeof(struct os_watch), ALLOC_SITE);
    *w = (struct os_watch){.a = a, .entered = entered, .enumerator = e, .notifier = n};
    return w;
}

static void os_unwatch(void *ctx, void *watch) {
    (void)ctx;
    struct os_watch *w = watch;
    HRESULT hr = w->enumerator->lpVtbl->UnregisterEndpointNotificationCallback(w->enumerator, &w->notifier->iface);
    if (FAILED(hr)) {
        struct error err = {0};
        os_hr_error(&err, "", hr);
        spt_log(spt_log_warn, "Failed to stop watching the audio devices: %s", err.text);
    }
    (void)os_notifier_release(&w->notifier->iface);
    w->enumerator->lpVtbl->Release(w->enumerator);
    os_com_leave(w->entered);
    alloc_c_free(w->a, w, ALLOC_SITE);
}

struct spt_cast_devices spt_cast_os_devices(struct allocator *a) {
    return (struct spt_cast_devices){
        .default_name = os_default_name,
        .names = os_names,
        .open = os_open,
        .start = os_start,
        .close = os_close,
        .watch = os_watch_devices,
        .unwatch = os_unwatch,
        .ctx = a,
    };
}

#else

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <time.h>

static const char os_no_audio[] = "no audio on this OS yet";

int64_t spt_cast_now_us(void) {
    static _Atomic int64_t base = -1;
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    int64_t us = ((int64_t)t.tv_sec * 1000000) + ((int64_t)t.tv_nsec / 1000);
    int64_t expected = -1;
    (void)atomic_compare_exchange_strong(&base, &expected, us);
    return us - atomic_load(&base);
}

void spt_cast_nodelay(struct platform_stream s) {
    int on = 1;
    (void)setsockopt((int)s.socket, IPPROTO_TCP, TCP_NODELAY, &on, (socklen_t)sizeof on);
}

static bool os_default_name(void *ctx, struct buf *out) {
    (void)ctx;
    (void)out;
    return false;
}

STATUS static enum status os_names(void *ctx, struct platform_buf_list *out, struct error *err) {
    (void)ctx;
    (void)out;
    error_set(err, "%s", os_no_audio);
    return status_failed;
}

STATUS static enum status os_open(void *ctx, str name, bool is_default, void **output, uint32_t *rate,
                                  size_t *channels, struct error *err) {
    (void)ctx;
    (void)name;
    (void)is_default;
    (void)output;
    (void)rate;
    (void)channels;
    error_set(err, "%s", os_no_audio);
    return status_failed;
}

STATUS static enum status os_start(void *ctx, void *output, struct spt_cast_render render, struct error *err) {
    (void)ctx;
    (void)output;
    (void)render;
    error_set(err, "%s", os_no_audio);
    return status_failed;
}

static void os_close(void *ctx, void *output) {
    (void)ctx;
    (void)output;
}

static void *os_watch_devices(void *ctx, struct spt_cast_device_notice notice) {
    (void)ctx;
    (void)notice;
    return nullptr;
}

static void os_unwatch(void *ctx, void *watch) {
    (void)ctx;
    (void)watch;
}

struct spt_cast_devices spt_cast_os_devices(struct allocator *a) {
    return (struct spt_cast_devices){
        .default_name = os_default_name,
        .names = os_names,
        .open = os_open,
        .start = os_start,
        .close = os_close,
        .watch = os_watch_devices,
        .unwatch = os_unwatch,
        .ctx = a,
    };
}

#endif

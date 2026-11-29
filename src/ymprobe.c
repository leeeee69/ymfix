/* ymprobe.c — iOS 探针（无 SDK / 不链接 libSystem，符号全部动态解析 + 少量 libSystem 声明）
 * 回答一个问题：抖音 delegate 回调里 CMSampleBufferGetImageBuffer(sbuf) 是否为 NULL。
 * 日志（NSLog → 爱思实时日志）：
 *   [ymprobe] installed on <class>
 *   [ymprobe] cls=<ptr> sbuf=<ptr> img=<ptr> w=<n> h=<n> pf=<hex>
 */
typedef __SIZE_TYPE__ size_t;
typedef __INT64_TYPE__ i64;
typedef __INT32_TYPE__ i32;
typedef unsigned __INT32_TYPE__ u32;

#define NULL ((void *)0)

/* --- objc runtime --- */
extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern void *class_getInstanceMethod(void *, void *);
extern void *method_getImplementation(void *);
extern void method_setImplementation(void *, void *);

/* --- libSystem (动态解析) --- */
extern void NSLog(void *fmt, ...);
extern int pthread_create(unsigned long *th, const void *attr, void *(*fn)(void *), void *arg);
extern int usleep(u32 usec);

/* --- CoreMedia / CoreVideo --- */
extern void *CMSampleBufferGetImageBuffer(void *);
extern size_t CVPixelBufferGetWidth(void *);
extern size_t CVPixelBufferGetHeight(void *);
extern u32 CVPixelBufferGetPixelFormatType(void *);

typedef void (*OrigFn)(void *, void *, void *, void *, void *);
static OrigFn g_orig = NULL;
static int g_installed = 0;

static void *ns(const char *s) {
    return objc_msgSend((void *)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), s);
}

static void probe_fn(void *self, void *cmd, void *out, void *sbuf, void *conn) {
    void *img = sbuf ? CMSampleBufferGetImageBuffer(sbuf) : NULL;
    long w = img ? (long)CVPixelBufferGetWidth(img) : 0;
    long h = img ? (long)CVPixelBufferGetHeight(img) : 0;
    long pf = img ? (long)CVPixelBufferGetPixelFormatType(img) : 0;

    NSLog(ns("[ymprobe] cls=%p sbuf=%p img=%p w=%ld h=%ld pf=%#lx"), self, sbuf, img, w, h, pf);
    if (g_orig) g_orig(self, cmd, out, sbuf, conn);
}

static int install_once(void) {
    const char *names[3] = {"IESMMCaptureKit", "NSKVONotifying_IESMMCaptureKit", "AVCaptureVideoDataOutput"};
    for (int i = 0; i < 3; i++) {
        void *cls = objc_getClass(names[i]);
        if (!cls) continue;
        void *m = class_getInstanceMethod(cls, sel_registerName("captureOutput:didOutputSampleBuffer:fromConnection:"));
        if (!m) continue;
        void *cur = method_getImplementation(m);
        if (!cur) continue;
        if (!g_orig) g_orig = (OrigFn)cur;
        method_setImplementation(m, (void *)probe_fn);
        g_installed = 1;
        NSLog(ns("[ymprobe] installed on %s"), names[i]);
        return 1;
    }
    return 0;
}

static void *poller(void *arg) {
    (void)arg;
    for (int i = 0; i < 40 && !g_installed; i++) {   /* 20s 内反复重试，压过一米的周期重装 */
        install_once();
        usleep(500000);
    }
    if (g_installed) {
        for (int i = 0; i < 40; i++) { usleep(500000); install_once(); }
    }
    return NULL;
}

__attribute__((constructor))
static void ymprobe_init(void) {
    NSLog(ns("[ymprobe] loaded"));
    install_once();
    unsigned long th = 0;
    pthread_create(&th, NULL, poller, NULL);
}

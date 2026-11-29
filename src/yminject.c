/* yminject.c — 抖音(IESMMCaptureKit) 帧注入器 v1（无 SDK 构建）
 * 原理：包住宿主 delegate 的 captureOutput:didOutputSampleBuffer:fromConnection:，
 *       用自建 CVPixelBuffer（与宿主 formatDescription 同尺寸/同格式）生成动态彩条，
 *       通过 CMSampleBufferCreateReadyWithImageBuffer 重建样本，再把新样本交给原 delegate。
 * 验证点：抖音预览应出现移动彩条；同时 NSLog 打 [yminject] swap ok w=.. h=..
 */
typedef __SIZE_TYPE__ size_t;
typedef __INT64_TYPE__ i64;
typedef __INT32_TYPE__ i32;
typedef unsigned __INT32_TYPE__ u32;
typedef unsigned __INT64_TYPE__ u64;
typedef unsigned char u8;
#define NULL ((void *)0)

extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern void *class_getInstanceMethod(void *, void *);
extern void *method_getImplementation(void *);
extern void method_setImplementation(void *, void *);
extern void NSLog(void *fmt, ...);
extern int pthread_create(unsigned long *th, const void *attr, void *(*fn)(void *), void *arg);
extern int usleep(u32 usec);

extern void *CMSampleBufferGetFormatDescription(void *);
extern void *CMSampleBufferGetImageBuffer(void *);
extern i32 CMVideoFormatDescriptionGetDimensions(void *, void *);
extern i32 CMSampleBufferGetSampleTimingInfo(void *, i64, void *);
extern i32 CMSampleBufferCreateReadyWithImageBuffer(void *, void *, void *, void *, void **);
extern i32 CVPixelBufferCreate(void *, size_t, size_t, u32, void *, void **);
extern i32 CVPixelBufferLockBaseAddress(void *, u64);
extern i32 CVPixelBufferUnlockBaseAddress(void *, u64);
extern void *CVPixelBufferGetBaseAddressOfPlane(void *, size_t);
extern size_t CVPixelBufferGetBytesPerRowOfPlane(void *, size_t);
extern size_t CVPixelBufferGetWidth(void *);
extern size_t CVPixelBufferGetHeight(void *);
extern u32 CVPixelBufferGetPixelFormatType(void *);
extern void CFRelease(void *);

typedef void (*OrigFn)(void *, void *, void *, void *, void *);
static OrigFn g_orig = NULL;
static void *g_frame = NULL;      /* 复用的 CVPixelBuffer */
static size_t g_w = 0, g_h = 0;
static u32 g_pf = 0;
static u64 g_tick = 0;
static int g_installed = 0;

static void *ns(const char *s) {
    return objc_msgSend((void *)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), s);
}

/* 生成一帧动态彩条（Y 平面画竖条 + 随时间平移；UV 置中性） */
static void fill_frame(void) {
    if (!g_frame) return;
    CVPixelBufferLockBaseAddress(g_frame, 0);
    u8 *y = (u8 *)CVPixelBufferGetBaseAddressOfPlane(g_frame, 0);
    size_t ystride = CVPixelBufferGetBytesPerRowOfPlane(g_frame, 0);
    if (y && g_h && g_w) {
        size_t shift = (size_t)((g_tick * 7) % g_w);
        for (size_t r = 0; r < g_h; r++) {
            u8 *row = y + r * ystride;
            for (size_t c = 0; c < g_w; c++) {
                size_t x = (c + shift) % g_w;
                u8 v = (u8)(16 + (x * 200 / g_w));
                row[c] = v;
            }
        }
    }
    void *uv = CVPixelBufferGetBaseAddressOfPlane(g_frame, 1);
    if (uv) {
        size_t ustride = CVPixelBufferGetBytesPerRowOfPlane(g_frame, 1);
        for (size_t r = 0; r < (g_h ? g_h / 2 : 0); r++)
            for (size_t c = 0; c < ustride; c++)
                ((u8 *)uv)[r * ustride + c] = 0x80;
    }
    CVPixelBufferUnlockBaseAddress(g_frame, 0);
    g_tick++;
}

static void ensure_frame(size_t w, size_t h, u32 pf) {
    if (g_frame && g_w == w && g_h == h && g_pf == pf) return;
    if (g_frame) { CFRelease(g_frame); g_frame = NULL; }
    void *out = NULL;
    i32 st = CVPixelBufferCreate(NULL, w, h, pf, NULL, &out);
    if (st == 0 && out) {
        g_frame = out; g_w = w; g_h = h; g_pf = pf;
        NSLog(ns("[yminject] frame alloc %ldx%ld pf=%#x"), (long)w, (long)h, (long)pf);
    } else {
        NSLog(ns("[yminject] frame alloc FAILED st=%d"), (int)st);
    }
}

static void inject_fn(void *self, void *cmd, void *out, void *sbuf, void *conn) {
    if (!sbuf) { if (g_orig) g_orig(self, cmd, out, sbuf, conn); return; }

    void *fd = CMSampleBufferGetFormatDescription(sbuf);
    if (!fd) { if (g_orig) g_orig(self, cmd, out, sbuf, conn); return; }

    /* 拿宿主尺寸（CMVideoDimensions {i32 w; i32 h;}） */
    i32 dims[2] = {0, 0};
    CMVideoFormatDescriptionGetDimensions(fd, dims);
    size_t w = (size_t)dims[0], h = (size_t)dims[1];
    if (!w || !h) { w = 720; h = 1280; }

    /* 宿主像素格式：有 imageBuffer 就用它的，否则按 420v */
    u32 pf = 0x34323076; /* '420v' */
    void *hostimg = CMSampleBufferGetImageBuffer(sbuf);
    if (hostimg) pf = CVPixelBufferGetPixelFormatType(hostimg);

    ensure_frame(w, h, pf);
    if (!g_frame) { if (g_orig) g_orig(self, cmd, out, sbuf, conn); return; }

    fill_frame();

    u8 timing[24];
    for (int i = 0; i < 24; i++) timing[i] = 0;
    CMSampleBufferGetSampleTimingInfo(sbuf, 0, timing);

    void *newbuf = NULL;
    i32 st = CMSampleBufferCreateReadyWithImageBuffer(NULL, g_frame, fd, timing, &newbuf);
    if (st == 0 && newbuf) {
        if ((g_tick & 0x3F) == 0)
            NSLog(ns("[yminject] swap ok %ldx%ld"), (long)w, (long)h);
        if (g_orig) g_orig(self, cmd, out, newbuf, conn);
        CFRelease(newbuf);
        return;
    }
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
        if (!cur || cur == (void *)inject_fn) continue;
        if (!g_orig) g_orig = (OrigFn)cur;
        method_setImplementation(m, (void *)inject_fn);
        g_installed = 1;
        NSLog(ns("[yminject] installed on %s"), names[i]);
        return 1;
    }
    return 0;
}

static void *poller(void *arg) {
    (void)arg;
    for (int i = 0; i < 60; i++) {     /* 30s 内反复压过一米的周期重装 */
        install_once();
        usleep(500000);
    }
    return NULL;
}

__attribute__((constructor))
static void yminject_init(void) {
    NSLog(ns("[yminject] loaded"));
    install_once();
    unsigned long th = 0;
    pthread_create(&th, NULL, poller, NULL);
}

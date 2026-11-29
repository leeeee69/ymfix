/* ymhookfix.c — 给「破甲版一米」补上抖音采集 hook（独立伴生插件，无 SDK 构建）
 *
 * 背景：一米 v5.0.502 在抖音(IESMMCaptureKit)上 swizzle 宿主 delegate 拿不到可用样本
 *       （cam=0x0 / processVideoSampleBuffer 不执行）。百川版的做法是：
 *         1) swizzle -[AVCaptureVideoDataOutput setSampleBufferDelegate:queue:]
 *         2) 把自己设为 delegate，原 delegate 记下来
 *         3) 收到帧后先喂给一米管线，再转发给原 delegate
 *       本文件就是把 1~3 补成独立 dylib，配合破甲版一米使用。
 *
 * 判据（NSLog → 爱思实时日志）：
 *   [ymhookfix] installed setter
 *   [ymhookfix] delegate swapped for output=<ptr>
 *   [ymhookfix] synth sbuf w=.. h=..   （宿主样本没有 imageBuffer 时）
 *   [ymhookfix] forwarded n=<count>
 */
typedef __SIZE_TYPE__ size_t;
typedef __INT64_TYPE__ i64;
typedef __INT32_TYPE__ i32;
typedef unsigned __INT32_TYPE__ u32;
typedef unsigned __INT64_TYPE__ u64;
typedef unsigned char u8;
#define NULL ((void *)0)

/* objc runtime */
extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern void *class_getInstanceMethod(void *, void *);
extern void *class_getSuperclass(void *);
extern void *method_getImplementation(void *);
extern void method_setImplementation(void *, void *);
extern void *objc_allocateClassPair(void *, const char *, size_t);
extern void objc_registerClassPair(void *);
extern signed char class_addMethod(void *, void *, void *, const char *);
extern void objc_setAssociatedObject(void *, const void *, void *, unsigned long);
extern void *objc_getAssociatedObject(void *, const void *);
extern signed char object_isClass(void *);

/* libSystem */
extern void NSLog(void *fmt, ...);
extern int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
extern int usleep(u32);

/* CoreMedia / CoreVideo */
extern void *CMSampleBufferGetFormatDescription(void *);
extern void *CMSampleBufferGetImageBuffer(void *);
extern i32 CMVideoFormatDescriptionGetDimensions(void *, void *);
extern i32 CMSampleBufferGetSampleTimingInfo(void *, i64, void *);
extern i32 CMSampleBufferCreateReadyWithImageBuffer(void *, void *, void *, void *, void **);
extern void CFRelease(void *);
extern void *CFRetain(void *);

static void *g_proxy = NULL;
static void *g_origSet = NULL;
static const char kDelegateKey = 'D';
static int g_callYimi = 0;
static long g_swapCount = 0, g_synthCount = 0, g_fwdCount = 0;

static void *ns(const char *s) {
    return objc_msgSend((void *)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), s);
}

/* 从一米管线取最新源帧 */
static void *pipeline_frame(void) {
    void *cls = objc_getClass("VCamManager");
    if (!cls) return NULL;
    void *mgr = objc_msgSend(cls, sel_registerName("shared"));
    if (!mgr) return NULL;
    void *pipe = objc_msgSend(mgr, sel_registerName("pipeline"));
    if (!pipe) return NULL;
    void *frame = objc_msgSend(pipe, sel_registerName("copyReadyNV12ForCamera"));
    if (!frame) frame = objc_msgSend(pipe, sel_registerName("readyNV12PixelBuffer"));
    if (!frame) frame = objc_msgSend(pipe, sel_registerName("sourcePixelBuffer"));
    return frame;
}

/* 把宿主样本替换成"有 imageBuffer"的样本；失败返回原样本 */
static void *synth_sample(void *sbuf, int *made) {
    *made = 0;
    void *img = CMSampleBufferGetImageBuffer(sbuf);
    if (img) return sbuf;

    void *fd = CMSampleBufferGetFormatDescription(sbuf);
    if (!fd) return sbuf;

    i32 dims[2] = {0, 0};
    CMVideoFormatDescriptionGetDimensions(fd, dims);
    if (dims[0] <= 0 || dims[1] <= 0) { dims[0] = 720; dims[1] = 1280; }

    void *frame = pipeline_frame();
    if (!frame) return sbuf;

    u8 timing[24];
    for (int i = 0; i < 24; i++) timing[i] = 0;
    CMSampleBufferGetSampleTimingInfo(sbuf, 0, timing);

    void *out = NULL;
    i32 st = CMSampleBufferCreateReadyWithImageBuffer(NULL, frame, fd, timing, &out);
    if (st == 0 && out) {
        *made = 1;
        g_synthCount++;
        if ((g_synthCount & 0x3F) == 1)
            NSLog(ns("[ymhookfix] synth sbuf %ldx%ld -> created"), (long)dims[0], (long)dims[1]);
        return out;
    }
    return sbuf;
}

static void proxy_didOutput(void *self, void *cmd, void *output, void *sbuf, void *conn) {
    void *delegate = objc_getAssociatedObject(output, &kDelegateKey);
    void *use = sbuf;
    int made = 0;
    if (sbuf) {
        NSLog(ns("[ymhookfix] enter didOutput"));
        use = synth_sample(sbuf, &made);
        NSLog(ns("[ymhookfix] synth made=%d"), made);
    }

    /* v2: 默认不调用一米（先隔离崩溃源） */
    if (g_callYimi) {
        void *cls = objc_getClass("VCamManager");
        if (cls) {
            void *mgr = objc_msgSend(cls, sel_registerName("shared"));
            if (mgr && use)
                objc_msgSend(mgr, sel_registerName("processVideoSampleBuffer:connection:"), use, conn);
        }
    }

    /* 再转发给宿主原 delegate（抖音据此渲染） */
    if (delegate) {
        void *resp = sel_registerName("captureOutput:didOutputSampleBuffer:fromConnection:");
        if (objc_msgSend(delegate, sel_registerName("respondsToSelector:"), resp))
            objc_msgSend(delegate, resp, output, use, conn);
    }
    g_fwdCount++;
    if ((g_fwdCount & 0x7F) == 1)
        NSLog(ns("[ymhookfix] forwarded n=%ld made=%d"), g_fwdCount, made);

    /* v2: 不释放，避免 copy 语义误判 */
}

static void proxy_didDrop(void *self, void *cmd, void *output, void *sbuf, void *conn) {
    void *delegate = objc_getAssociatedObject(output, &kDelegateKey);
    if (delegate) {
        void *resp = sel_registerName("captureOutput:didDropSampleBuffer:fromConnection:");
        if (objc_msgSend(delegate, sel_registerName("respondsToSelector:"), resp))
            objc_msgSend(delegate, resp, output, sbuf, conn);
    }
}

static void my_set_delegate(void *self, void *cmd, void *delegate, void *queue) {
    if (delegate && delegate != g_proxy) {
        objc_setAssociatedObject(self, &kDelegateKey, delegate, 1 /* RETAIN_NONATOMIC */);
        g_swapCount++;
        if (g_swapCount < 8)
            NSLog(ns("[ymhookfix] delegate swapped for output=%p"), self);
        ((void (*)(void *, void *, void *, void *))g_origSet)(self, cmd, g_proxy, queue);
        return;
    }
    ((void (*)(void *, void *, void *, void *))g_origSet)(self, cmd, delegate, queue);
}

static void build_proxy(void) {
    if (g_proxy) return;
    void *cls = objc_allocateClassPair(objc_getClass("NSObject"), "YHFrameProxy", 0);
    if (!cls) return;
    class_addMethod(cls, sel_registerName("captureOutput:didOutputSampleBuffer:fromConnection:"),
                    (void *)proxy_didOutput, "v40@0:8@16@24@32");
    class_addMethod(cls, sel_registerName("captureOutput:didDropSampleBuffer:fromConnection:"),
                    (void *)proxy_didDrop, "v40@0:8@16@24@32");
    objc_registerClassPair(cls);
    g_proxy = objc_msgSend((void *)cls, sel_registerName("new"));
}

static int install_once(void) {
    build_proxy();
    if (!g_proxy) return 0;
    void *cls = objc_getClass("AVCaptureVideoDataOutput");
    if (!cls) return 0;
    void *m = class_getInstanceMethod(cls, sel_registerName("setSampleBufferDelegate:queue:"));
    if (!m) return 0;
    void *cur = method_getImplementation(m);
    if (!cur || cur == (void *)my_set_delegate) return 1;
    g_origSet = cur;
    method_setImplementation(m, (void *)my_set_delegate);
    NSLog(ns("[ymhookfix] installed setter (orig=%p)"), cur);
    return 1;
}

static void *poller(void *arg) {
    (void)arg;
    for (int i = 0; i < 80; i++) {
        install_once();
        usleep(500000);
    }
    return NULL;
}

__attribute__((constructor))
static void ymhookfix_init(void) {
    NSLog(ns("[ymhookfix] loaded v2"));
    /* v2: 安装交给 poller，延迟进行，避开 dyld 初始化期 */
    unsigned long th = 0;
    pthread_create(&th, NULL, poller, NULL);
}

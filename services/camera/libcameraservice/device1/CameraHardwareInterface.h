/*
 * Copyright (C) 2008 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef ANDROID_HARDWARE_CAMERA_HARDWARE_INTERFACE_H
#define ANDROID_HARDWARE_CAMERA_HARDWARE_INTERFACE_H

#include <binder/IMemory.h>
#include <binder/MemoryBase.h>
#include <binder/MemoryHeapBase.h>
#include <utils/RefBase.h>
#include <utils/CallStack.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <ui/GraphicBuffer.h>
#include <camera/Camera.h>
#include <camera/CameraParameters.h>
#include <cutils/properties.h>


#include <system/window.h>
#include "hardware/camera.h"
#ifdef USE_MEMORY_HEAP_ION
#include <binder/MemoryHeapIon.h>
#endif

namespace android {

/* lte26007: 联芯相机 HAL 完整参数表。HAL 的 get_parameters 是坏的
 * (camtest7/8 实机验证: 无论传什么串, 返回 -38/NULL/0x80000000 等
 * 错误码), 而 set_parameters 正常 (rc=0)。本表依 HAL
 * initDefaultParameters 的 dump 日志重建: supported-* 列表逐字取自
 * HAL dump, cs/is-str 等私有键值取自 dump, zoom-ratios 为合成值。
 * getParameters 直接返回本表, setParameters 发送前把 app 未带的键补上 */
static const char lc_full_parms[] =
    "preview-size=640x480;preview-format=yuv420sp;preview-fps-range=4000,30000;"
    "picture-size=640x480;picture-format=jpeg;jpeg-quality=90;"
    "jpeg-thumbnail-width=320;jpeg-thumbnail-height=240;jpeg-thumbnail-quality=90;"
    "flash-mode=off;focus-mode=auto;whitebalance=auto;scene-mode=auto;effect=none;"
    "exposure-compensation=0;zoom=0;zoom-supported=true;max-zoom=10;"
    "zoom-ratios=100,113,127,142,158,174,191,209,228,248,271;"
    "iso=auto;iso-mode-values=auto,100,200,400,800;"
    "sharpness=0;saturation=0;contrast=0;brightness=0;"
    "sharpness-step=1;saturation-step=1;contrast-step=1;brightness-step=1;"
    "exposure-step=0.33;cs=off;is-str=off;antibanding=50hz;video-stabilization=false;"
    "zsl-supported=false;"
    "preview-size-values=1280x720,768x432,720x480,640x480,640x352,352x288,320x240,176x144;"
    "picture-size-values=3264x2448,3264x1836,2560x1920,2560x1440,2048x1536,2048x1152,1920x1080,1600x1200,1280x960,1280x720,1024x768,640x480,640x352;"
    "preview-format-values=yuv420sp,yuv420p;"
    "picture-format-values=jpeg;"
    "flash-mode-values=off,auto,on,red-eye,torch;"
    "focus-mode-values=auto,infinity,macro,continuous-auto,continuous-video,continuous-picture;"
    "scene-mode-values=auto,action,portrait,landscape,night,night-portrait,theatre,beach,snow,sunset,steadyphoto,fireworks,sports,party,candlelight,barcode,normal,hdr,flowers;"
    "effect-values=none,mono,negative,solarize,sepia,posterize,whiteboard,blackboard,aqua;"
    "whitebalance-values=auto,incandescent,fluorescent,warm-fluorescent,daylight,cloudy-daylight,twilight,shade;"
    "antibanding-values=auto,50hz,60hz,off;"
    "jpeg-thumbnail-size-values=320x240,0x0;"
    "preview-fps-range-values=(4000,30000);"
    "focal-length=3.85;horizontal-view-angle=60;vertical-view-angle=45;"
    "max-exposure-compensation=6;min-exposure-compensation=-6;exposure-compensation-step=0.33;"
    "video-stabilization-supported=true;"
    "max-num-metering-areas=1;max-num-focus-areas=1;"
    "smooth-zoom-supported=false;preferred-preview-size-for-video=640x480;"
    "orientation=0;rotation=0;";

typedef void (*notify_callback)(int32_t msgType,
                            int32_t ext1,
                            int32_t ext2,
                            void* user);

typedef void (*data_callback)(int32_t msgType,
                            const sp<IMemory> &dataPtr,
                            camera_frame_metadata_t *metadata,
                            void* user);

/* lte26007: 联芯相机 HAL (camera.lc1860) 的 camera_device_ops 布局与
 * AOSP 不一致: 它在 cancel_auto_focus 之后插入了 need_flash 槽, 导致从
 * take_picture 起所有槽整体偏移一格。运行时 ops 表实测 (camtest12b):
 *   [15]=needFlash  [16]=takePicture  [17]=cancelPicture  [18]=setParameters
 *   [19]=getParameters [20]=destroy?  [21]=sendCommand    [22]=release
 *   [23]=dump
 * CameraService 按 AOSP 槽序调用, 若不重排则:
 *   take_picture 实际执行 needFlash wrapper -> 拍照静默失败;
 *   get_parameters 实际执行 setParameters wrapper -> 返回错误码;
 *   send_command 实际执行 destroy wrapper -> free 野指针崩溃。
 * 按 AOSP 槽序重排后 HAL 无需任何二进制补丁。 */
static inline void fixupLcCameraOps(camera_device_t *dev) {
    /* ★ 幂等保护: HAL 是进程级单例, open 被多次调用时会重复进入本函数。
     * 若重复重排, 第二次的 L[19] 已是第一次重排后的 dump wrapper,
     * get_parameters 槽会被写成 dump -> app 重开相机时 "getParameters
     * 空/崩溃"（实机崩溃栈: getParameters -> HAL dump -> CameraParameters
     * ::dump -> SIGSEGV）。进程内只允许重排一次。 */
    static bool sLcOpsFixed = false;
    char hw[PROPERTY_VALUE_MAX];
    property_get("ro.hardware", hw, "");
    if (strcmp(hw, "leadcoreinnopower") != 0 || dev == NULL || dev->ops == NULL) {
        return;
    }
    if (sLcOpsFixed) {
        return;   /* 已重排过, 避免二次错位 */
    }
    sLcOpsFixed = true;
    void **o = (void **)dev->ops;
    void *l15 = o[15], *l16 = o[16], *l17 = o[17], *l18 = o[18],
         *l19 = o[19], *l21 = o[21], *l22 = o[22], *l23 = o[23];
    void *all[] = { l15, l16, l17, l18, l19, l21, l22, l23 };
    for (size_t i = 0; i < sizeof(all)/sizeof(all[0]); i++) {
        if ((uintptr_t)all[i] < 0x1000) {
            ALOGW("lte26007: unexpected camera ops layout, skip remap");
            return;
        }
    }
    o[15] = l16;   /* take_picture   <- 联芯 takePicture wrapper   (vtable+68) */
    o[16] = l17;   /* cancel_picture <- 联芯 cancelPicture wrapper (vtable+72) */
    o[17] = l18;   /* set_parameters <- 联芯 setParameters wrapper (vtable+80) */
    o[18] = l19;   /* get_parameters <- 联芯 getParameters wrapper (vtable+84) */
    o[19] = l23;   /* dump           <- 联芯 dump wrapper          (vtable+76) */
    o[20] = l21;   /* send_command   <- 联芯 sendCommand wrapper   (vtable+88) */
    o[21] = l22;   /* release        <- 联芯 release wrapper       (vtable+100) */
}

/* lte26007: 联芯 H1 JPEG 硬件编码器 (libOMX.hantro.H1.image.encoder.so) 的
 * h1enc EWLInit 用 semget(key=32880, nsems=2, semflg=2) 检查预置信号量,
 * 而它自己的创建路径用 IPC_CREAT|002 建段: mode=002 时 owner 权限位
 * (mode>>6)=0, 而 ipcperms 的 requested_mode=(2>>6)|(2>>3)|2 = 2 要求
 * owner 可写 -> 返回 EACCES -> "binary_semaphore_allocation error:
 * Permission denied" -> "Init EWL is fail" -> "jpeg encode failed"
 * (拍照拍完但无法出片)。预创建 mode=0666 的同 key 段 (owner rw=6 满足
 * requested=2) 让 h1enc 检查通过。实测: 预创建后 "EWLInit: Return 成功"。 */
static inline void precreateVpuSem() {
    /* ARM EABI: __NR_semget = 299, __NR_semctl = 300
     * (bionic kernel/arch-arm/asm/unistd.h) */
    long __id = syscall(299, 32880 /* key */, 2 /* nsems */,
                        01000 /* IPC_CREAT */ | 0666);
    if (__id < 0)
        __id = syscall(299, 32880, 2, 0 /* 查询已存在段 */);
    /* h1enc (EWLInit) 只在"自己新建段"时初始化信号量值: 它调用
     * binary_semaphore_initialize(sem, 0) 和 (sem, 1), 该函数内部恒定
     * semctl(SETVAL, 1) -> 两个 sem 都是 1 (sem[0]=硬件互斥位,
     * sem[1]=完成位)。段已存在则跳过初始化, 预创建的段必须按此语义
     * 设置 (0 会让 EWLReserveHw 永久阻塞)。SETVAL=16。 */
    if (__id >= 0) {
        syscall(300, __id, 0 /*semnum*/, 16 /*SETVAL*/, 1 /*val*/);
        syscall(300, __id, 1 /*semnum*/, 16 /*SETVAL*/, 1 /*val*/);
    }
}

typedef void (*data_callback_timestamp)(nsecs_t timestamp,
                            int32_t msgType,
                            const sp<IMemory> &dataPtr,
                            void *user);

/**
 * CameraHardwareInterface.h defines the interface to the
 * camera hardware abstraction layer, used for setting and getting
 * parameters, live previewing, and taking pictures. It is used for
 * HAL devices with version CAMERA_DEVICE_API_VERSION_1_0 only.
 *
 * It is a referenced counted interface with RefBase as its base class.
 * CameraService calls openCameraHardware() to retrieve a strong pointer to the
 * instance of this interface and may be called multiple times. The
 * following steps describe a typical sequence:
 *
 *   -# After CameraService calls openCameraHardware(), getParameters() and
 *      setParameters() are used to initialize the camera instance.
 *   -# startPreview() is called.
 *
 * Prior to taking a picture, CameraService often calls autofocus(). When auto
 * focusing has completed, the camera instance sends a CAMERA_MSG_FOCUS notification,
 * which informs the application whether focusing was successful. The camera instance
 * only sends this message once and it is up  to the application to call autoFocus()
 * again if refocusing is desired.
 *
 * CameraService calls takePicture() to request the camera instance take a
 * picture. At this point, if a shutter, postview, raw, and/or compressed
 * callback is desired, the corresponding message must be enabled. Any memory
 * provided in a data callback must be copied if it's needed after returning.
 */

class CameraHardwareInterface : public virtual RefBase {
public:
    CameraHardwareInterface(const char *name) : mParmsCached(false)
    {
        mDevice = 0;
        mName = name;
    }

    ~CameraHardwareInterface()
    {
        ALOGI("Destroying camera %s", mName.string());
        if(mDevice) {
            int rc = mDevice->common.close(&mDevice->common);
            if (rc != OK)
                ALOGE("Could not close camera %s: %d", mName.string(), rc);
        }
    }

    status_t initialize(hw_module_t *module)
    {
        ALOGI("Opening camera %s", mName.string());
        int rc = module->methods->open(module, mName.string(),
                                       (hw_device_t **)&mDevice);
        if (rc != OK) {
            ALOGE("Could not open camera %s: %d", mName.string(), rc);
            return rc;
        }
        fixupLcCameraOps(mDevice);
        precreateVpuSem();
        initHalPreviewWindow();
        return rc;
    }

    /** Set the ANativeWindow to which preview frames are sent */
    status_t setPreviewWindow(const sp<ANativeWindow>& buf)
    {
        ALOGV("%s(%s) buf %p", __FUNCTION__, mName.string(), buf.get());

        if (mDevice->ops->set_preview_window) {
            mPreviewWindow = buf;
            mHalPreviewWindow.user = this;
            ALOGV("%s &mHalPreviewWindow %p mHalPreviewWindow.user %p", __FUNCTION__,
                    &mHalPreviewWindow, mHalPreviewWindow.user);
            return mDevice->ops->set_preview_window(mDevice,
                    buf.get() ? &mHalPreviewWindow.nw : 0);
        }
        return INVALID_OPERATION;
    }

    /** Set the notification and data callbacks */
    void setCallbacks(notify_callback notify_cb,
                      data_callback data_cb,
                      data_callback_timestamp data_cb_timestamp,
                      void* user)
    {
        mNotifyCb = notify_cb;
        mDataCb = data_cb;
        mDataCbTimestamp = data_cb_timestamp;
        mCbUser = user;

        ALOGV("%s(%s)", __FUNCTION__, mName.string());

        if (mDevice->ops->set_callbacks) {
            mDevice->ops->set_callbacks(mDevice,
                                   __notify_cb,
                                   __data_cb,
                                   __data_cb_timestamp,
                                   __get_memory,
                                   this);
        }
    }

    /**
     * The following three functions all take a msgtype,
     * which is a bitmask of the messages defined in
     * include/ui/Camera.h
     */

    /**
     * Enable a message, or set of messages.
     */
    void enableMsgType(int32_t msgType)
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->enable_msg_type)
            mDevice->ops->enable_msg_type(mDevice, msgType);
    }

    /**
     * Disable a message, or a set of messages.
     *
     * Once received a call to disableMsgType(CAMERA_MSG_VIDEO_FRAME), camera hal
     * should not rely on its client to call releaseRecordingFrame() to release
     * video recording frames sent out by the cameral hal before and after the
     * disableMsgType(CAMERA_MSG_VIDEO_FRAME) call. Camera hal clients must not
     * modify/access any video recording frame after calling
     * disableMsgType(CAMERA_MSG_VIDEO_FRAME).
     */
    void disableMsgType(int32_t msgType)
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->disable_msg_type)
            mDevice->ops->disable_msg_type(mDevice, msgType);
    }

    /**
     * Query whether a message, or a set of messages, is enabled.
     * Note that this is operates as an AND, if any of the messages
     * queried are off, this will return false.
     */
    int msgTypeEnabled(int32_t msgType)
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->msg_type_enabled)
            return mDevice->ops->msg_type_enabled(mDevice, msgType);
        return false;
    }

    /**
     * Start preview mode.
     */
    status_t startPreview()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->start_preview)
            return mDevice->ops->start_preview(mDevice);
        return INVALID_OPERATION;
    }

    /**
     * Stop a previously started preview.
     */
    void stopPreview()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->stop_preview)
            mDevice->ops->stop_preview(mDevice);
    }

    /**
     * Returns true if preview is enabled.
     */
    int previewEnabled()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->preview_enabled)
            return mDevice->ops->preview_enabled(mDevice);
        return false;
    }

    /**
     * Request the camera hal to store meta data or real YUV data in
     * the video buffers send out via CAMERA_MSG_VIDEO_FRRAME for a
     * recording session. If it is not called, the default camera
     * hal behavior is to store real YUV data in the video buffers.
     *
     * This method should be called before startRecording() in order
     * to be effective.
     *
     * If meta data is stored in the video buffers, it is up to the
     * receiver of the video buffers to interpret the contents and
     * to find the actual frame data with the help of the meta data
     * in the buffer. How this is done is outside of the scope of
     * this method.
     *
     * Some camera hal may not support storing meta data in the video
     * buffers, but all camera hal should support storing real YUV data
     * in the video buffers. If the camera hal does not support storing
     * the meta data in the video buffers when it is requested to do
     * do, INVALID_OPERATION must be returned. It is very useful for
     * the camera hal to pass meta data rather than the actual frame
     * data directly to the video encoder, since the amount of the
     * uncompressed frame data can be very large if video size is large.
     *
     * @param enable if true to instruct the camera hal to store
     *      meta data in the video buffers; false to instruct
     *      the camera hal to store real YUV data in the video
     *      buffers.
     *
     * @return OK on success.
     */

    status_t storeMetaDataInBuffers(int enable)
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->store_meta_data_in_buffers)
            return mDevice->ops->store_meta_data_in_buffers(mDevice, enable);
        return enable ? INVALID_OPERATION: OK;
    }

    /**
     * Start record mode. When a record image is available a CAMERA_MSG_VIDEO_FRAME
     * message is sent with the corresponding frame. Every record frame must be released
     * by a cameral hal client via releaseRecordingFrame() before the client calls
     * disableMsgType(CAMERA_MSG_VIDEO_FRAME). After the client calls
     * disableMsgType(CAMERA_MSG_VIDEO_FRAME), it is camera hal's responsibility
     * to manage the life-cycle of the video recording frames, and the client must
     * not modify/access any video recording frames.
     */
    status_t startRecording()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->start_recording)
            return mDevice->ops->start_recording(mDevice);
        return INVALID_OPERATION;
    }

    /**
     * Stop a previously started recording.
     */
    void stopRecording()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->stop_recording)
            mDevice->ops->stop_recording(mDevice);
    }

    /**
     * Returns true if recording is enabled.
     */
    int recordingEnabled()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->recording_enabled)
            return mDevice->ops->recording_enabled(mDevice);
        return false;
    }

    /**
     * Release a record frame previously returned by CAMERA_MSG_VIDEO_FRAME.
     *
     * It is camera hal client's responsibility to release video recording
     * frames sent out by the camera hal before the camera hal receives
     * a call to disableMsgType(CAMERA_MSG_VIDEO_FRAME). After it receives
     * the call to disableMsgType(CAMERA_MSG_VIDEO_FRAME), it is camera hal's
     * responsibility of managing the life-cycle of the video recording
     * frames.
     */
    void releaseRecordingFrame(const sp<IMemory>& mem)
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->release_recording_frame) {
            ssize_t offset;
            size_t size;
            sp<IMemoryHeap> heap = mem->getMemory(&offset, &size);
            void *data = ((uint8_t *)heap->base()) + offset;
            return mDevice->ops->release_recording_frame(mDevice, data);
        }
    }

    /**
     * Start auto focus, the notification callback routine is called
     * with CAMERA_MSG_FOCUS once when focusing is complete. autoFocus()
     * will be called again if another auto focus is needed.
     */
    status_t autoFocus()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->auto_focus)
            return mDevice->ops->auto_focus(mDevice);
        return INVALID_OPERATION;
    }

    /**
     * Cancels auto-focus function. If the auto-focus is still in progress,
     * this function will cancel it. Whether the auto-focus is in progress
     * or not, this function will return the focus position to the default.
     * If the camera does not support auto-focus, this is a no-op.
     */
    status_t cancelAutoFocus()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        /* lte26007: HAL wrapper 层在对象析构/异常状态下调用会 blx 0
         * SIGSEGV (tombstone #01=0x22c73, CameraClient::cancelAutoFocus),
         * 吞掉该调用; AF 中断丢失可接受 */
        return OK;
    }

    /**
     * Take a picture.
     */
    status_t takePicture()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->take_picture) {
            return mDevice->ops->take_picture(mDevice);
        }
        ALOGE("lte26007: HAL take_picture is NULL");
        return INVALID_OPERATION;
    }

    /**
     * Cancel a picture that was started with takePicture.  Calling this
     * method when no picture is being taken is a no-op.
     */
    status_t cancelPicture()
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->cancel_picture)
            return mDevice->ops->cancel_picture(mDevice);
        return INVALID_OPERATION;
    }

    /**
     * Set the camera parameters. This returns BAD_VALUE if any parameter is
     * invalid or not supported. */
    status_t setParameters(const CameraParameters &params)
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        mCachedParms = params;
        mParmsCached = true;
        if (!mDevice->ops->set_parameters)
            return INVALID_OPERATION;
        /* lte26007: 联芯 HAL setParameters 需要其完整参数表(75 键)里的私有键
         * (continuous-shoot-mode/zsl/... 缺任何一个 getInt 返回 -1 即失败)。
         * app 的参数来自 getParameters (HAL 真实表) 因此键是齐全的。
         * 另外拍照后 HAL 内部 mParameters 成员可能被破坏（实机复现：拍照→
         * 退出→重开），此时 setParameters 对任何键都失败。**任何错误码
         * 均容忍为 OK**，保证 app 不因 setParameters 抛异常崩溃（参数实际
         * 生效性降低，但可用性优先）。 */
        String8 flat = params.flatten();
        status_t __r = mDevice->ops->set_parameters(mDevice, flat.string());
        if (__r != OK) {
            ALOGW("lte26007: HAL setParameters ret=%d (len=%zu) tolerated",
                  __r, flat.size());
            return OK;
        }
        return __r;
    }

    /* lte26007: 缓存参数 (联芯 HAL get_parameters 经 ops 重排后已工作正常,
     * camtest21 实测返回 2323 字节完整参数表。原 lc_full_parms 绕行已废弃) */
    mutable CameraParameters mCachedParms;
    mutable bool mParmsCached;

    /** Return the camera parameters. */
    CameraParameters getParameters() const
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        CameraParameters parms;
        if (!mDevice->ops->get_parameters) {
            ALOGE("lte26007: HAL get_parameters NULL!");
            return parms;
        }
        if (!mParmsCached) {
            char *temp = mDevice->ops->get_parameters(mDevice);
            if (temp && temp[0]) {
                parms.unflatten(String8(temp));
                free(temp);
            } else {
                /* lte26007: 实机复现——拍照后 app 退出/被杀, 再次打开时
                 * HAL 的 get_parameters 返回 NULL/空串。实测 HAL 对象
                 * this+0x88 (mParameters.mMap.mCount) 被写入一个指针样垃圾值
                 * (拍照流程错位写, 与 vtable 错位同源), 而 mStorage/mCapacity
                 * 完好。把 mCount 恢复为 mCapacity (数组容量) 后重试即恢复。
                 * 恢复失败再用重建的完整参数表兜底保证 app 不崩。 */
                ALOGW("lte26007: HAL get_parameters %s, repairing mCount",
                      temp ? "empty" : "NULL");
                if (temp) free(temp);
                void *__priv = ((void**)mDevice)[0x44/4];
                if (__priv) {
                    void **__p = (void**)__priv;
                    unsigned *__u = (unsigned*)((char*)__priv + 0x84);
                    if (__p[0x84/4] && __u[2] && __u[2] < 1000 && __u[1] > __u[2]) {
                        __u[1] = __u[2];   /* mCount := mCapacity */
                        char *__retry = mDevice->ops->get_parameters(mDevice);
                        if (__retry && __retry[0]) {
                            parms.unflatten(String8(__retry));
                            ALOGW("lte26007: mCount repaired, HAL parms recovered");
                            free(__retry);
                        } else {
                            if (__retry) free(__retry);
                            ALOGW("lte26007: repair failed, using rebuilt table");
                            parms.unflatten(String8(lc_full_parms));
                        }
                    } else {
                        parms.unflatten(String8(lc_full_parms));
                    }
                } else {
                    parms.unflatten(String8(lc_full_parms));
                }
            }
            {
                /* lte26007: 联芯 JPEG 编码链上限 1920 (getJpegPP:
                 * "output image(3264,2448) is large than PP's maxPpOutPicWidth(1920)"
                 * -> getJpeg2D/getJpegPP encode fail -> jpeg encode failed)。
                 * HAL 默认 picture-size=3264x2448 会导致拍照最终 JPEG 失败。
                 * 实测 1920x1080(16:9) 会让内核 ISP snapshot capture 超时
                 * ("Start capture failed -62"), sensor 原生是 4:3, 因此用
                 * 同宽高比的 1280x960。 */
                int pw = 0, ph = 0;
                parms.getPictureSize(&pw, &ph);
                if (pw > 1920) {
                    ALOGW("lte26007: picture-size %dx%d over JPEG limit, forcing 1280x960", pw, ph);
                    parms.setPictureSize(1280, 960);
                }
                /* lte26007: Stagefright CameraSource 用 video-size-values 判断
                 * 录像尺寸 (HAL 不报告该键 -> "Camera does not support
                 * setVideoSize()" -> "Video dimension (1920x1080) is
                 * unsupported" -> MediaRecorder start failed -19)。
                 * 联芯 H1 视频编码器 maxEncodedWidth=1920, 补上支持列表。 */
                if (!parms.get("video-size-values")) {
                    parms.set("video-size-values",
                              "1920x1080,1280x720,720x480,640x480");
                    ALOGW("lte26007: injected video-size-values for CameraSource");
                }
                mCachedParms = parms;
                mParmsCached = true;
            }
            return parms;
        }
        return mCachedParms;
    }

    /**
     * Send command to camera driver.
     */
    status_t sendCommand(int32_t cmd, int32_t arg1, int32_t arg2)
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->send_command)
            return mDevice->ops->send_command(mDevice, cmd, arg1, arg2);
        return INVALID_OPERATION;
    }

    /**
     * Release the hardware resources owned by this object.  Note that this is
     * *not* done in the destructor.
     */
    void release() {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->release)
            mDevice->ops->release(mDevice);
    }

    /**
     * Dump state of the camera hardware
     */
    status_t dump(int fd, const Vector<String16>& /*args*/) const
    {
        ALOGV("%s(%s)", __FUNCTION__, mName.string());
        if (mDevice->ops->dump)
            return mDevice->ops->dump(mDevice, fd);
        return OK; // It's fine if the HAL doesn't implement dump()
    }

private:
    camera_device_t *mDevice;
    String8 mName;

    static void __notify_cb(int32_t msg_type, int32_t ext1,
                            int32_t ext2, void *user)
    {
        ALOGV("%s", __FUNCTION__);
        CameraHardwareInterface *__this =
                static_cast<CameraHardwareInterface *>(user);
        __this->mNotifyCb(msg_type, ext1, ext2, __this->mCbUser);
    }

    static void __data_cb(int32_t msg_type,
                          const camera_memory_t *data, unsigned int index,
                          camera_frame_metadata_t *metadata,
                          void *user)
    {
        ALOGV("%s", __FUNCTION__);
        CameraHardwareInterface *__this =
                static_cast<CameraHardwareInterface *>(user);
        if (data != NULL) {
          sp<CameraHeapMemory> mem(static_cast<CameraHeapMemory *>(data->handle));
          if (index >= mem->mNumBufs) {
            ALOGE("%s: invalid buffer index %d, max allowed is %d", __FUNCTION__,
                 index, mem->mNumBufs);
            return;
          }
          __this->mDataCb(msg_type, mem->mBuffers[index], metadata, __this->mCbUser);
        } else {
          __this->mDataCb(msg_type, NULL, metadata, __this->mCbUser);
        }
    }

    static void __data_cb_timestamp(nsecs_t timestamp, int32_t msg_type,
                             const camera_memory_t *data, unsigned index,
                             void *user)
    {
        ALOGV("%s", __FUNCTION__);
        CameraHardwareInterface *__this =
                static_cast<CameraHardwareInterface *>(user);
        // Start refcounting the heap object from here on.  When the clients
        // drop all references, it will be destroyed (as well as the enclosed
        // MemoryHeapBase.
        sp<CameraHeapMemory> mem(static_cast<CameraHeapMemory *>(data->handle));
        if (index >= mem->mNumBufs) {
            ALOGE("%s: invalid buffer index %d, max allowed is %d", __FUNCTION__,
                 index, mem->mNumBufs);
            return;
        }
        __this->mDataCbTimestamp(timestamp, msg_type, mem->mBuffers[index], __this->mCbUser);
    }

    // This is a utility class that combines a MemoryHeapBase and a MemoryBase
    // in one.  Since we tend to use them in a one-to-one relationship, this is
    // handy.

    class CameraHeapMemory : public RefBase {
    public:
#ifdef USE_MEMORY_HEAP_ION
        CameraHeapMemory(int fd, size_t buf_size, uint_t num_buffers = 1, uint32_t flags = 0) :
#else
        CameraHeapMemory(int fd, size_t buf_size, uint_t num_buffers = 1) :
#endif
                         mBufSize(buf_size),
                         mNumBufs(num_buffers)
        {
#ifdef USE_MEMORY_HEAP_ION
            mHeap = new MemoryHeapIon(fd, buf_size * num_buffers, flags);
#else
            mHeap = new MemoryHeapBase(fd, buf_size * num_buffers);
#endif
            commonInitialization();
        }

#ifdef USE_MEMORY_HEAP_ION
        CameraHeapMemory(size_t buf_size, uint_t num_buffers = 1, uint32_t flags = 0) :
#else
        CameraHeapMemory(size_t buf_size, uint_t num_buffers = 1) :
#endif
                         mBufSize(buf_size),
                         mNumBufs(num_buffers)
        {
#ifdef USE_MEMORY_HEAP_ION
            mHeap = new MemoryHeapIon(buf_size * num_buffers, flags);
#else
            mHeap = new MemoryHeapBase(buf_size * num_buffers);
#endif
            commonInitialization();
        }

        void commonInitialization()
        {
            handle.data = mHeap->base();
            handle.size = mBufSize * mNumBufs;
            handle.handle = this;

            mBuffers = new sp<MemoryBase>[mNumBufs];
            for (uint_t i = 0; i < mNumBufs; i++)
                mBuffers[i] = new MemoryBase(mHeap,
                                             i * mBufSize,
                                             mBufSize);

            handle.release = __put_memory;
        }

        virtual ~CameraHeapMemory()
        {
            delete [] mBuffers;
        }

        size_t mBufSize;
        uint_t mNumBufs;
        sp<MemoryHeapBase> mHeap;
        sp<MemoryBase> *mBuffers;

        camera_memory_t handle;
    };

#ifdef USE_MEMORY_HEAP_ION
    static camera_memory_t* __get_memory(int fd, size_t buf_size, uint_t num_bufs,
                                         void *ion_fd)
#else
    static camera_memory_t* __get_memory(int fd, size_t buf_size, uint_t num_bufs,
                                         void *user __attribute__((unused)))
#endif
    {
        CameraHeapMemory *mem;
        if (fd < 0)
#ifdef USE_MEMORY_HEAP_ION
            mem = new CameraHeapMemory(buf_size, num_bufs, *((uint32_t *)ion_fd));
#else
            mem = new CameraHeapMemory(buf_size, num_bufs);
#endif
        else
#ifdef USE_MEMORY_HEAP_ION
            mem = new CameraHeapMemory(fd, buf_size, num_bufs, *((uint32_t *)ion_fd));
#else
            mem = new CameraHeapMemory(fd, buf_size, num_bufs);
#endif
#ifdef USE_MEMORY_HEAP_ION
        if (ion_fd)
            *((int *) ion_fd) = mem->mHeap->getHeapID();
#endif
        mem->incStrong(mem);
        return &mem->handle;
    }

    static void __put_memory(camera_memory_t *data)
    {
        if (!data)
            return;

        CameraHeapMemory *mem = static_cast<CameraHeapMemory *>(data->handle);
        mem->decStrong(mem);
    }

    static ANativeWindow *__to_anw(void *user)
    {
        CameraHardwareInterface *__this =
                reinterpret_cast<CameraHardwareInterface *>(user);
        return __this->mPreviewWindow.get();
    }
#define anw(n) __to_anw(((struct camera_preview_window *)n)->user)

    static int __dequeue_buffer(struct preview_stream_ops* w,
                                buffer_handle_t** buffer, int *stride)
    {
        int rc;
        ANativeWindow *a = anw(w);
        ANativeWindowBuffer* anb;
        rc = native_window_dequeue_buffer_and_wait(a, &anb);
        if (!rc) {
            *buffer = &anb->handle;
            *stride = anb->stride;
        }
        return rc;
    }

#ifndef container_of
#define container_of(ptr, type, member) ({                      \
        const typeof(((type *) 0)->member) *__mptr = (ptr);     \
        (type *) ((char *) __mptr - (char *)(&((type *)0)->member)); })
#endif

    static int __lock_buffer(struct preview_stream_ops* w,
                      buffer_handle_t* /*buffer*/)
    {
        ANativeWindow *a = anw(w);
        (void)a;
        return 0;
    }

    static int __enqueue_buffer(struct preview_stream_ops* w,
                      buffer_handle_t* buffer)
    {
        ANativeWindow *a = anw(w);
        return a->queueBuffer(a,
                  container_of(buffer, ANativeWindowBuffer, handle), -1);
    }

    static int __cancel_buffer(struct preview_stream_ops* w,
                      buffer_handle_t* buffer)
    {
        ANativeWindow *a = anw(w);
        return a->cancelBuffer(a,
                  container_of(buffer, ANativeWindowBuffer, handle), -1);
    }

    static int __set_buffer_count(struct preview_stream_ops* w, int count)
    {
        ANativeWindow *a = anw(w);
        return native_window_set_buffer_count(a, count);
    }

    static int __set_buffers_geometry(struct preview_stream_ops* w,
                      int width, int height, int format)
    {
        ANativeWindow *a = anw(w);
        return native_window_set_buffers_geometry(a,
                          width, height, format);
    }

    static int __set_crop(struct preview_stream_ops *w,
                      int left, int top, int right, int bottom)
    {
        ANativeWindow *a = anw(w);
        android_native_rect_t crop;
        crop.left = left;
        crop.top = top;
        crop.right = right;
        crop.bottom = bottom;
        return native_window_set_crop(a, &crop);
    }

    static int __set_timestamp(struct preview_stream_ops *w,
                               int64_t timestamp) {
        ANativeWindow *a = anw(w);
        return native_window_set_buffers_timestamp(a, timestamp);
    }

    static int __set_usage(struct preview_stream_ops* w, int usage)
    {
        ANativeWindow *a = anw(w);
        return native_window_set_usage(a, usage);
    }

    static int __set_swap_interval(struct preview_stream_ops *w, int interval)
    {
        ANativeWindow *a = anw(w);
        return a->setSwapInterval(a, interval);
    }

    static int __get_min_undequeued_buffer_count(
                      const struct preview_stream_ops *w,
                      int *count)
    {
        ANativeWindow *a = anw(w);
        return a->query(a, NATIVE_WINDOW_MIN_UNDEQUEUED_BUFFERS, count);
    }

    void initHalPreviewWindow()
    {
        mHalPreviewWindow.nw.cancel_buffer = __cancel_buffer;
        mHalPreviewWindow.nw.lock_buffer = __lock_buffer;
        mHalPreviewWindow.nw.dequeue_buffer = __dequeue_buffer;
        mHalPreviewWindow.nw.enqueue_buffer = __enqueue_buffer;
        mHalPreviewWindow.nw.set_buffer_count = __set_buffer_count;
        mHalPreviewWindow.nw.set_buffers_geometry = __set_buffers_geometry;
        mHalPreviewWindow.nw.set_crop = __set_crop;
        mHalPreviewWindow.nw.set_timestamp = __set_timestamp;
        mHalPreviewWindow.nw.set_usage = __set_usage;
        mHalPreviewWindow.nw.set_swap_interval = __set_swap_interval;

        mHalPreviewWindow.nw.get_min_undequeued_buffer_count =
                __get_min_undequeued_buffer_count;
    }

    sp<ANativeWindow>        mPreviewWindow;

    struct camera_preview_window {
        struct preview_stream_ops nw;
        void *user;
    };

    struct camera_preview_window mHalPreviewWindow;

    notify_callback         mNotifyCb;
    data_callback           mDataCb;
    data_callback_timestamp mDataCbTimestamp;
    void *mCbUser;
};

};  // namespace android

#endif

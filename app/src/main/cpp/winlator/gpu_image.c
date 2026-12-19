#include <android/log.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>

#define EGL_EGLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <jni.h>
#include <unistd.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

#define LOG_TAG "System.out"
#define printf(...) __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG, __VA_ARGS__)
#define HAL_PIXEL_FORMAT_BGRA_8888 5
#define GPU_IMAGE_LOCK_READ 1
#define GPU_IMAGE_LOCK_WRITE 2

static int describeAndRecord(JNIEnv *env, jobject obj, AHardwareBuffer *ahb, AHardwareBuffer_Desc *outDesc) {
    AHardwareBuffer_Desc d = {};
    AHardwareBuffer_describe(ahb, &d);
    if (d.width == 0 || d.height == 0 || d.stride == 0 || d.stride > SHRT_MAX ||
        (uint64_t)d.stride * (uint64_t)d.height > (uint64_t)(INT64_MAX / 4)) {
        printf("Invalid AHardwareBuffer %ux%u stride=%u\n", d.width, d.height, d.stride);
        return -1;
    }
    jclass cls = (*env)->GetObjectClass(env, obj);
    if (!cls) return -1;
    jmethodID mid = (*env)->GetMethodID(env, cls, "setBufferInfo", "(SJ)V");
    (*env)->DeleteLocalRef(env, cls);
    if (!mid) return -1;
    (*env)->CallVoidMethod(env, obj, mid, (jshort)d.stride, (jlong)d.usage);
    if ((*env)->ExceptionCheck(env)) return -1;
    if (outDesc) *outDesc = d;
    return 0;
}

// Function to create an EGL image from a hardware buffer
EGLImageKHR createImageKHR(AHardwareBuffer* hardwareBuffer, int textureId) {
    if (!hardwareBuffer) {
        printf("createImageKHR: Invalid AHardwareBuffer pointer\n");
        return NULL;
    }

    const EGLint attribList[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    AHardwareBuffer_acquire(hardwareBuffer);

    EGLClientBuffer clientBuffer = eglGetNativeClientBufferANDROID(hardwareBuffer);
    if (!clientBuffer) {
        printf("Failed to get native client buffer\n");
        AHardwareBuffer_release(hardwareBuffer);
        return NULL;
    }

    EGLDisplay eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (eglDisplay == EGL_NO_DISPLAY) {
        printf("Invalid EGLDisplay\n");
        AHardwareBuffer_release(hardwareBuffer);
        return NULL;
    }

    EGLImageKHR imageKHR = eglCreateImageKHR(eglDisplay, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuffer, attribList);
    if (!imageKHR) {
        printf("Failed to create EGLImageKHR\n");
        AHardwareBuffer_release(hardwareBuffer);
        return NULL;
    }

    glBindTexture(GL_TEXTURE_2D, textureId);
    if (glGetError() != GL_NO_ERROR) {
        printf("Failed to bind texture\n");
        eglDestroyImageKHR(eglDisplay, imageKHR);
        AHardwareBuffer_release(hardwareBuffer);
        return NULL;
    }

    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, imageKHR);
    if (glGetError() != GL_NO_ERROR) {
        printf("Failed to bind EGLImage to texture\n");
        eglDestroyImageKHR(eglDisplay, imageKHR);
        AHardwareBuffer_release(hardwareBuffer);
        return NULL;
    }

    glBindTexture(GL_TEXTURE_2D, 0);

    return imageKHR;
}

// Function to create a hardware buffer
AHardwareBuffer* createHardwareBuffer(int width, int height) {
    if (width <= 0 || height <= 0) return NULL;
    AHardwareBuffer_Desc buffDesc = {};
    buffDesc.width = width;
    buffDesc.height = height;
    buffDesc.layers = 1;
    buffDesc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                     AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
                     AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    buffDesc.format = HAL_PIXEL_FORMAT_BGRA_8888;

    AHardwareBuffer *hardwareBuffer = NULL;
    if (AHardwareBuffer_allocate(&buffDesc, &hardwareBuffer) != 0) {
        printf("Failed to allocate AHardwareBuffer\n");
        return NULL;
    }

    return hardwareBuffer;
}

// JNI method to extract a hardware buffer from a socketpair
JNIEXPORT jlong JNICALL
Java_com_winlator_cmod_renderer_GPUImage_hardwareBufferFromSocket(JNIEnv *env, jobject obj, jint fd) {
    AHardwareBuffer *ahb = NULL;
    uint8_t buf = 1;
    if ((write(fd, &buf, 1)) == -1 ||
        (AHardwareBuffer_recvHandleFromUnixSocket(fd, &ahb)) != 0 || !ahb) {
        printf("Failed to extract hardware buffer from socketpair\n");
        return 0;
    }
    AHardwareBuffer_Desc d = {};
    if (describeAndRecord(env, obj, ahb, &d) != 0) {
        AHardwareBuffer_release(ahb);
        return 0;
    }
    printf("Imported AHB %ux%u stride=%u usage=0x%llx cpuRead=%d cpuWrite=%d\n",
           d.width, d.height, d.stride, (unsigned long long)d.usage,
           (d.usage & AHARDWAREBUFFER_USAGE_CPU_READ_MASK) != 0,
           (d.usage & AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK) != 0);
    return (jlong)ahb;
}

// JNI method to create a hardware buffer
JNIEXPORT jlong JNICALL
Java_com_winlator_cmod_renderer_GPUImage_createHardwareBuffer(JNIEnv *env, jobject obj, jshort width, jshort height) {
    AHardwareBuffer *buffer = createHardwareBuffer(width, height);
    if (!buffer) {
        printf("Failed to create hardware buffer\n");
        return 0;
    }
    if (describeAndRecord(env, obj, buffer, NULL) != 0) {
        AHardwareBuffer_release(buffer);
        return 0;
    }
    return (jlong)buffer;
}

// JNI method to create an EGL image
JNIEXPORT jlong JNICALL
Java_com_winlator_cmod_renderer_GPUImage_createImageKHR(JNIEnv *env, jclass obj, jlong hardwareBufferPtr, jint textureId) {
    AHardwareBuffer* hardwareBuffer = (AHardwareBuffer*)hardwareBufferPtr;
    if (!hardwareBuffer) {
        printf("Invalid AHardwareBuffer pointer\n");
        return 0;
    }
    return (jlong)createImageKHR(hardwareBuffer, textureId);
}

// JNI method to destroy a hardware buffer
JNIEXPORT void JNICALL
Java_com_winlator_cmod_renderer_GPUImage_acquireHardwareBuffer(JNIEnv *env, jclass obj, jlong hardwareBufferPtr) {
    if (hardwareBufferPtr) AHardwareBuffer_acquire((AHardwareBuffer*)hardwareBufferPtr);
}

JNIEXPORT void JNICALL
Java_com_winlator_cmod_renderer_GPUImage_destroyHardwareBuffer(JNIEnv *env, jclass obj, jlong hardwareBufferPtr) {
    if (hardwareBufferPtr) AHardwareBuffer_release((AHardwareBuffer*)hardwareBufferPtr);
}

JNIEXPORT jobject JNICALL
Java_com_winlator_cmod_renderer_GPUImage_lockHardwareBuffer(JNIEnv *env, jobject obj, jlong hardwareBufferPtr, jint accessMode) {
    AHardwareBuffer *ahb = (AHardwareBuffer*)hardwareBufferPtr;
    if (!ahb || accessMode == 0 || (accessMode & ~(GPU_IMAGE_LOCK_READ | GPU_IMAGE_LOCK_WRITE)) != 0) return NULL;

    AHardwareBuffer_Desc d = {};
    AHardwareBuffer_describe(ahb, &d);
    if ((accessMode & GPU_IMAGE_LOCK_READ) && !(d.usage & AHARDWAREBUFFER_USAGE_CPU_READ_MASK)) {
        printf("AHB lock(READ) skipped: usage=0x%llx lacks CPU_READ\n", (unsigned long long)d.usage);
        return NULL;
    }
    if ((accessMode & GPU_IMAGE_LOCK_WRITE) && !(d.usage & AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK)) {
        printf("AHB lock(WRITE) skipped: usage=0x%llx lacks CPU_WRITE\n", (unsigned long long)d.usage);
        return NULL;
    }

    uint64_t lockUsage = 0;
    if (accessMode & GPU_IMAGE_LOCK_READ) lockUsage |= AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
    if (accessMode & GPU_IMAGE_LOCK_WRITE) lockUsage |= AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;

    void *addr = NULL;
    if (AHardwareBuffer_lock(ahb, lockUsage, -1, NULL, &addr) != 0 || !addr) {
        printf("Failed to lock AHardwareBuffer (usage=0x%llx)\n", (unsigned long long)lockUsage);
        return NULL;
    }
    if (describeAndRecord(env, obj, ahb, &d) != 0) {
        AHardwareBuffer_unlock(ahb, NULL);
        return NULL;
    }
    jobject buffer = (*env)->NewDirectByteBuffer(env, addr, (jlong)d.stride * (jlong)d.height * 4);
    if (!buffer || (*env)->ExceptionCheck(env)) {
        AHardwareBuffer_unlock(ahb, NULL);
        return NULL;
    }
    return buffer;
}

JNIEXPORT void JNICALL
Java_com_winlator_cmod_renderer_GPUImage_unlockHardwareBuffer(JNIEnv *env, jclass obj, jlong hardwareBufferPtr) {
    if (hardwareBufferPtr) {
        if (AHardwareBuffer_unlock((AHardwareBuffer*)hardwareBufferPtr, NULL) != 0) {
            printf("Failed to unlock AHardwareBuffer\n");
        }
    }
}

// JNI method to destroy an EGL image
JNIEXPORT void JNICALL
Java_com_winlator_cmod_renderer_GPUImage_destroyImageKHR(JNIEnv *env, jclass obj, jlong imageKHRPtr) {
    EGLImageKHR imageKHR = (EGLImageKHR)imageKHRPtr;
    if (imageKHR) {
        EGLDisplay eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        eglDestroyImageKHR(eglDisplay, imageKHR);
    }
}

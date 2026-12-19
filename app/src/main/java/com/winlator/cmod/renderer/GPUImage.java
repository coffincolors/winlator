package com.winlator.cmod.renderer;

import androidx.annotation.Keep;
import com.winlator.cmod.xserver.Drawable;
import java.nio.ByteBuffer;
import java.util.concurrent.locks.ReentrantLock;

public class GPUImage extends Texture {
    public static final int LOCK_READ = 1;
    public static final int LOCK_WRITE = 2;

    private final Object stateLock = new Object();
    private final ReentrantLock cpuLock = new ReentrantLock();
    private long hardwareBufferPtr;
    private long imageKHRPtr;
    private volatile short stride;
    private volatile long usageFlags;
    private static boolean supported = false;

    static {
        System.loadLibrary("winlator");
    }

    public static final class BufferLock implements AutoCloseable {
        public final ByteBuffer data;
        public final short stride;
        private final GPUImage owner;
        private long ptr;

        private BufferLock(GPUImage owner, long ptr, ByteBuffer data, short stride) {
            this.owner = owner; this.ptr = ptr; this.data = data; this.stride = stride;
        }

        @Override
        public void close() {
            long ref = ptr;
            if (ref == 0) return;
            ptr = 0;
            try { unlockHardwareBuffer(ref); }
            finally {
                try { destroyHardwareBuffer(ref); }
                finally { owner.cpuLock.unlock(); }
            }
        }
    }

    public static final class MultiBufferLock implements AutoCloseable {
        private final GPUImage[] owners;
        private final long[] refs;
        private final ByteBuffer[] buffers;
        private final short[] strides;
        private final int count;
        private boolean closed;

        private MultiBufferLock(GPUImage[] o, long[] r, ByteBuffer[] b, short[] s, int c) {
            owners = o; refs = r; buffers = b; strides = s; count = c;
        }

        public ByteBuffer bufferFor(GPUImage img) {
            for (int i = 0; i < count; i++) if (owners[i] == img) return buffers[i];
            return null;
        }

        public short strideFor(GPUImage img) {
            for (int i = 0; i < count; i++) if (owners[i] == img) return strides[i];
            return 0;
        }

        @Override
        public void close() {
            if (closed) return;
            closed = true;
            closeEntries(owners, refs, buffers, count, count, count);
        }
    }

    private static void closeEntries(GPUImage[] o, long[] r, ByteBuffer[] b, int locked, int acq, int held) {
        for (int i = locked - 1; i >= 0; i--) {
            if (b[i] != null && r[i] != 0) {
                try { unlockHardwareBuffer(r[i]); } catch (Throwable ignored) {}
                b[i] = null;
            }
        }
        for (int i = acq - 1; i >= 0; i--) {
            if (r[i] != 0) { long p = r[i]; r[i] = 0; try { destroyHardwareBuffer(p); } catch (Throwable ignored) {} }
        }
        for (int i = held - 1; i >= 0; i--) o[i].cpuLock.unlock();
    }

    public static MultiBufferLock lockMultiple(GPUImage[] req, int[] reqModes) {
        GPUImage[] owners = new GPUImage[req.length];
        long[] refs = new long[req.length];
        int[] modes = new int[req.length];
        int count = 0;
        try {
            for (int i = 0; i < req.length; i++) {
                if (req[i] == null) continue;
                long ref = req[i].acquireBufferRef();
                if (ref == 0) { closeEntries(owners, refs, new ByteBuffer[count], 0, count, 0); return null; }
                int idx = -1;
                for (int j = 0; j < count; j++) if (refs[j] == ref) { idx = j; break; }
                if (idx >= 0) { modes[idx] |= reqModes[i]; destroyHardwareBuffer(ref); }
                else { owners[count] = req[i]; refs[count] = ref; modes[count] = reqModes[i]; count++; }
            }
        } catch (Throwable t) {
            closeEntries(owners, refs, new ByteBuffer[count], 0, count, 0);
            throw t;
        }
        for (int i = 1; i < count; i++) {
            GPUImage ko = owners[i]; long kr = refs[i]; int km = modes[i]; int j = i - 1;
            while (j >= 0 && Long.compareUnsigned(refs[j], kr) > 0) {
                owners[j + 1] = owners[j]; refs[j + 1] = refs[j]; modes[j + 1] = modes[j]; j--;
            }
            owners[j + 1] = ko; refs[j + 1] = kr; modes[j + 1] = km;
        }
        ByteBuffer[] bufs = new ByteBuffer[count];
        short[] strides = new short[count];
        int held = 0, locked = 0;
        try {
            for (int i = 0; i < count; i++) { owners[i].cpuLock.lock(); held++; }
            for (int i = 0; i < count; i++) {
                bufs[i] = owners[i].lockHardwareBuffer(refs[i], modes[i]);
                if (bufs[i] == null) { closeEntries(owners, refs, bufs, locked, count, held); return null; }
                strides[i] = owners[i].stride; locked++;
            }
            return new MultiBufferLock(owners, refs, bufs, strides, count);
        } catch (Throwable t) {
            closeEntries(owners, refs, bufs, locked, count, held);
            throw t;
        }
    }

    public GPUImage(short width, short height) {
        hardwareBufferPtr = createHardwareBuffer(width, height);
        if (hardwareBufferPtr == 0) System.err.println("Error: Failed to create hardware buffer");
    }

    public GPUImage(int socketFd) {
        hardwareBufferPtr = hardwareBufferFromSocket(socketFd);
        if (hardwareBufferPtr == 0) System.err.println("Error: Failed to create hardware buffer");
    }

    private long acquireBufferRef() {
        synchronized (stateLock) {
            if (hardwareBufferPtr == 0) return 0;
            acquireHardwareBuffer(hardwareBufferPtr);
            return hardwareBufferPtr;
        }
    }

    public BufferLock lock(int accessMode) {
        cpuLock.lock();
        long ref = 0;
        boolean locked = false;
        try {
            ref = acquireBufferRef();
            if (ref == 0) { cpuLock.unlock(); return null; }
            ByteBuffer buf = lockHardwareBuffer(ref, accessMode);
            if (buf == null) { destroyHardwareBuffer(ref); cpuLock.unlock(); return null; }
            locked = true;
            return new BufferLock(this, ref, buf, stride);
        } catch (Throwable t) {
            if (locked) try { unlockHardwareBuffer(ref); } catch (Throwable ignored) {}
            if (ref != 0) try { destroyHardwareBuffer(ref); } catch (Throwable ignored) {}
            cpuLock.unlock();
            throw t;
        }
    }

    @Override
    public void allocateTexture(short width, short height, ByteBuffer data) {
        if (isAllocated()) return;
        super.allocateTexture(width, height, null);
        long ref = acquireBufferRef();
        if (ref != 0) {
            long imgPtr = 0;
            try { imgPtr = createImageKHR(ref, textureId); }
            finally { destroyHardwareBuffer(ref); }
            if (imgPtr != 0) {
                synchronized (stateLock) {
                    if (hardwareBufferPtr != 0) imageKHRPtr = imgPtr;
                    else destroyImageKHR(imgPtr);
                }
            } else {
                System.err.println("Error: Failed to create EGL image");
                long toRelease;
                synchronized (stateLock) { toRelease = hardwareBufferPtr; hardwareBufferPtr = 0; }
                if (toRelease != 0) destroyHardwareBuffer(toRelease);
            }
        }
    }

    @Override
    public void updateFromDrawable(Drawable drawable) {
        if (!isAllocated()) allocateTexture(drawable.width, drawable.height, null);
        needsUpdate = false;
    }

    public boolean isValid() { synchronized (stateLock) { return hardwareBufferPtr != 0 && stride > 0; } }
    public short getStride() { return stride; }
    public long getUsageFlags() { return usageFlags; }

    @Keep
    private void setBufferInfo(short stride, long usageFlags) {
        this.stride = stride;
        this.usageFlags = usageFlags;
    }

    @Override
    public void destroy() {
        long imgPtr, bufPtr;
        synchronized (stateLock) {
            imgPtr = imageKHRPtr; imageKHRPtr = 0;
            bufPtr = hardwareBufferPtr; hardwareBufferPtr = 0;
        }
        if (imgPtr != 0) destroyImageKHR(imgPtr);
        if (bufPtr != 0) destroyHardwareBuffer(bufPtr);
        super.destroy();
    }

    public static boolean isSupported() { return supported; }

    public static void checkIsSupported() {
        final short size = 8;
        GPUImage gpuImage = new GPUImage(size, size);
        try {
            gpuImage.allocateTexture(size, size, null);
            boolean lockOk = false;
            if (gpuImage.hardwareBufferPtr != 0 && gpuImage.imageKHRPtr != 0) {
                try (BufferLock lock = gpuImage.lock(LOCK_WRITE)) {
                    lockOk = lock != null && lock.data != null && lock.stride > 0;
                }
            }
            supported = gpuImage.hardwareBufferPtr != 0 && gpuImage.imageKHRPtr != 0 && lockOk;
        } finally {
            gpuImage.destroy();
        }
    }

    private native long hardwareBufferFromSocket(int fd);
    private native long createHardwareBuffer(short width, short height);
    private static native void acquireHardwareBuffer(long hardwareBufferPtr);
    private static native void destroyHardwareBuffer(long hardwareBufferPtr);
    private native ByteBuffer lockHardwareBuffer(long hardwareBufferPtr, int accessMode);
    private static native void unlockHardwareBuffer(long hardwareBufferPtr);
    private native long createImageKHR(long hardwareBufferPtr, int textureId);
    private static native void destroyImageKHR(long imageKHRPtr);
}

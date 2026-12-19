package com.winlator.cmod.xserver;

import android.graphics.Bitmap;
import com.winlator.cmod.renderer.GPUImage;
import java.nio.ByteBuffer;

public class Pixmap extends XResource {
    public final Drawable drawable;

    public Pixmap(Drawable drawable) {
        super(drawable.id);
        this.drawable = drawable;
    }

    public Bitmap toBitmap(Pixmap maskPixmap) {
        Bitmap bitmap = Bitmap.createBitmap(drawable.width, drawable.height, Bitmap.Config.ARGB_8888);
        GPUImage cGpu = drawable.getTexture() instanceof GPUImage ? (GPUImage)drawable.getTexture() : null;
        GPUImage mGpu = maskPixmap != null && maskPixmap.drawable.getTexture() instanceof GPUImage ? (GPUImage)maskPixmap.drawable.getTexture() : null;
        try (GPUImage.MultiBufferLock locks = (cGpu != null || mGpu != null)
                ? GPUImage.lockMultiple(new GPUImage[]{cGpu, mGpu}, new int[]{GPUImage.LOCK_READ, GPUImage.LOCK_READ}) : null) {
            if ((cGpu != null || mGpu != null) && locks == null) return bitmap;
            ByteBuffer maskData = maskPixmap != null ? (mGpu != null ? locks.bufferFor(mGpu) : maskPixmap.drawable.getData()) : null;
            toBitmap(cGpu != null ? locks.bufferFor(cGpu) : drawable.getData(), maskData, bitmap);
        }
        return bitmap;
    }

    private static native void toBitmap(ByteBuffer colorData, ByteBuffer maskData, Bitmap bitmap);
}

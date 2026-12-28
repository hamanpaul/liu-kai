package com.hamanpaul.liukai.decoder;

/** One immutable lookup image. Keep the handle private and serialize close with lookup. */
public final class NativeIndex implements AutoCloseable {
    static { System.loadLibrary("liukai_decoder"); }
    private long handle;

    public NativeIndex(byte[] image) {
        if (image == null) throw new IllegalArgumentException("Missing index");
        handle = open(image);
    }

    /** Unicode code points in candidate order. No platform-specific assist keys. */
    public synchronized int[] candidates(int mode, String code) {
        return lookup(checked(mode), mode, code);
    }

    public synchronized String[] codesOf(int mode, int scalar) {
        return reverse(checked(mode), mode, scalar);
    }

    public synchronized int nextMask(int mode, String prefix) {
        return next(checked(mode), mode, prefix);
    }

    public synchronized long layout(int mode) {
        return metadata(checked(mode), mode);
    }

    public synchronized int maxFrequency(int mode, int scalar) {
        return frequency(checked(mode), mode, scalar);
    }

    /** High 32 bits contain a scalar, low 32 bits contain the packed roots. */
    public synchronized long[] wildcard(int mode, String pattern, int limit) {
        if (pattern == null) throw new NullPointerException("Missing pattern");
        return matches(checked(mode), mode, pattern, limit);
    }

    public static native String symbols();

    private long checked(int mode) {
        if (handle == 0) throw new IllegalStateException("Closed index");
        if (mode < 0 || mode >= 4) throw new IllegalArgumentException("Invalid mode");
        return handle;
    }

    @Override public synchronized void close() {
        if (handle != 0) {
            release(handle);
            handle = 0;
        }
    }

    private static native long open(byte[] image);
    private static native void release(long handle);
    private static native int[] lookup(long handle, int mode, String key);
    private static native String[] reverse(long handle, int mode, int scalar);
    private static native int next(long handle, int mode, String prefix);
    private static native long metadata(long handle, int mode);
    private static native int frequency(long handle, int mode, int scalar);
    private static native long[] matches(long handle, int mode, String pattern, int limit);
}

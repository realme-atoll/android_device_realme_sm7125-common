// SPDX-License-Identifier: Apache-2.0

package androidx.camera.extensions.impl;

import android.graphics.ImageFormat;
import android.hardware.DataSpace;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.TotalCaptureResult;
import android.media.Image;
import android.media.ImageWriter;
import android.util.Pair;
import android.util.Size;
import android.view.Surface;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Executor;

/**
 * Fuse HDR exposures or denoise Night frames in YUV. The framework encodes
 * the result as an SDR JPEG. This processor handles still photos only.
 * All buffers belong to the current capture. Never retain a client's input image.
 */
final class BurstProcessor implements CaptureProcessorImpl {
    static final int FRAMES = 3;
    // Distinguish the last stage of a Night burst from an HDR bracket.
    // Auto can change its preview decision while the burst is in flight.
    static final int HDR_LAST = 2;
    static final int NIGHT_LAST = 3;
    // A difference of roughly 10% of full scale receives zero weight.
    private static final int OUTLIER_LIMIT = 24;

    private final BurstImageCapture mExtender;
    private ImageWriter mWriter;

    BurstProcessor(BurstImageCapture extender) {
        mExtender = extender;
    }

    @Override
    public synchronized void onOutputSurface(Surface surface, int format) {
        close();
        mWriter = ImageWriter.newInstance(surface, 2, ImageFormat.YUV_420_888);
    }

    synchronized void close() {
        if (mWriter != null) mWriter.close();
        mWriter = null;
    }

    @Override
    public void process(Map<Integer, Pair<Image, TotalCaptureResult>> frames) {
        process(frames, null, null);
    }

    @Override
    public void process(Map<Integer, Pair<Image, TotalCaptureResult>> frames,
            ProcessResultImpl callback, Executor executor) {
        Pair<Image, TotalCaptureResult> base = frames.get(0);
        if (!valid(base)) return;
        long timestamp = base.first.getTimestamp();
        Pair<Image, TotalCaptureResult> second = frames.get(1);
        boolean night = frames.containsKey(NIGHT_LAST);
        Pair<Image, TotalCaptureResult> third = frames.get(night ? NIGHT_LAST : HDR_LAST);
        // A partial burst cannot produce HDR or temporal denoising. Preserve
        // the reference image and its timestamp if a secondary stage is lost.
        if (!valid(second) || !valid(third)) {
            second = third = base;
            night = false;
        }
        // Check the returned exposure times and sensitivities. If the HAL
        // clamped an HDR bracket, use the noise reduction path instead.
        double reference = exposure(base.second);
        double shorter = exposure(second.second);
        double longer = exposure(third.second);
        boolean hdr = !night && isBracket(reference, shorter, longer);
        if (android.util.Log.isLoggable("RmxFusion", android.util.Log.DEBUG)) {
            android.util.Log.d("RmxFusion", mExtender.mode() + " night=" + night + " hdr=" + hdr
                    + " ns*ISO=" + reference + "," + shorter + "," + longer
                    + " timestamps=" + timestamp + "," + second.first.getTimestamp()
                    + "," + third.first.getTimestamp());
        }
        if (!write(base.first, second.first, third.first, timestamp, hdr, night)) return;
        if (callback != null) {
            List<Pair<CaptureResult.Key, Object>> values = new ArrayList<>();
            for (CaptureResult.Key<?> key : mExtender.getAvailableCaptureResultKeys()) {
                Object value = base.second.get(key);
                if (value != null) values.add(Pair.create(key, value));
            }
            Runnable done = () -> callback.onCaptureCompleted(timestamp, values);
            if (executor == null) done.run();
            else executor.execute(done);
        }
    }

    private static boolean valid(Pair<Image, TotalCaptureResult> frame) {
        return frame != null && frame.first != null && frame.second != null;
    }

    private static double exposure(TotalCaptureResult result) {
        Long time = result.get(CaptureResult.SENSOR_EXPOSURE_TIME);
        Integer iso = result.get(CaptureResult.SENSOR_SENSITIVITY);
        return time == null || iso == null ? 0 : (double) time * iso;
    }

    static boolean isBracket(double base, double shorter, double longer) {
        return shorter > 0 && shorter <= base * 0.75 && longer >= base * 1.25;
    }

    private synchronized boolean write(Image base, Image middle, Image high, long timestamp,
            boolean hdr, boolean night) {
        // The extension may have been closed during a camera handoff.
        if (mWriter == null) return false;
        Image output = mWriter.dequeueInputImage();
        try {
            output.setTimestamp(timestamp);
            Image.Plane[] original = base.getPlanes();
            Image.Plane[] second = middle.getPlanes();
            Image.Plane[] third = high.getPlanes();
            Image.Plane[] target = output.getPlanes();
            byte[] curve = night ? nightCurve(sampleLuma(original[0], base.getWidth(),
                    base.getHeight()), DataSpace.getRange(base.getDataSpace()) ==
                            DataSpace.RANGE_LIMITED) : null;
            for (int i = 0; i < target.length; i++) {
                int subsample = i == 0 ? 1 : 2;
                merge(original[i], second[i], third[i], target[i],
                        output.getWidth() / subsample, output.getHeight() / subsample,
                        hdr, i == 0, i == 0 ? curve : null);
            }
            mWriter.queueInputImage(output);
            output = null;
            return true;
        } finally {
            if (output != null) output.close();
        }
    }

    // Estimate brightness on a sparse grid. Read only active Y samples,
    // since row padding and pixel stride depend on the camera provider.
    private static double sampleLuma(Image.Plane plane, int width, int height) {
        ByteBuffer data = plane.getBuffer();
        int dx = Math.max(1, width / 64);
        int dy = Math.max(1, height / 64);
        int sum = 0;
        int count = 0;
        for (int y = dy / 2; y < height; y += dy) {
            int row = data.position() + y * plane.getRowStride();
            for (int x = dx / 2; x < width; x += dx) {
                sum += data.get(row + x * plane.getPixelStride()) & 0xff;
                count++;
            }
        }
        return (double) sum / count;
    }

    // Night applies a luma curve after denoising, even if AE hit its exposure limit.
    // Lift shadows after noise reduction, preserving the input range's black and
    // white. A smooth shoulder keeps highlights from clipping. Cap the gain
    // in very dark scenes to avoid turning sensor noise into bright speckles.
    static byte[] nightCurve(double mean, boolean limited) {
        final int black = limited ? 16 : 0;
        final int white = limited ? 235 : 255;
        // Aim just below mid-grey. YUV stills can use the full JPEG range.
        final double target = black + 0.44 * (white - black);
        if (mean >= target) return null;
        double gain = Math.min(4.0, (target - black) / Math.max(1, mean - black));
        byte[] curve = new byte[256];
        for (int y = 0; y < curve.length; y++) {
            double x = (y - black) / (double) (white - black);
            curve[y] = (byte) (y <= black || y >= white ? y :
                    black + Math.round((white - black) * x * gain / (1 + x * (gain - 1))));
        }
        return curve;
    }

    // Limit work space to four rows. U and V can share storage, have different
    // offsets, and use a pixel stride of two. Never overwrite the other channel.
    private static void merge(Image.Plane first, Image.Plane second, Image.Plane third,
            Image.Plane output, int width, int height, boolean hdr, boolean luma, byte[] curve) {
        PlaneRow a = new PlaneRow(first, width);
        PlaneRow b = new PlaneRow(second, width);
        PlaneRow c = new PlaneRow(third, width);
        ByteBuffer dst = output.getBuffer().duplicate();
        int start = dst.position();
        int stride = output.getPixelStride();
        byte[] row = new byte[width];
        for (int y = 0; y < height; y++) {
            a.read(y);
            if (hdr && !luma) {
                // Keep the reference chroma to avoid coloured edges on motion.
                for (int x = 0; x < width; x++) row[x] = (byte) a.get(x);
            } else {
                b.read(y);
                c.read(y);
                for (int x = 0; x < width; x++) {
                    int value = hdr ? fuse(a.get(x), b.get(x), c.get(x))
                            : combine(a.get(x), b.get(x), c.get(x));
                    row[x] = curve == null ? (byte) value : curve[value];
                }
            }
            int offset = start + y * output.getRowStride();
            if (stride == 1) {
                dst.position(offset);
                dst.put(row);
            } else {
                for (int x = 0; x < width; x++) dst.put(offset + x * stride, row[x]);
            }
        }
    }

    // Fuse already tone-mapped luma. Select the longer exposure in shadows
    // and the shorter one in highlights. Fade to the reference at mid-grey
    // and reject inverted or implausibly large changes from moving objects.
    static int fuse(int base, int shorter, int longer) {
        if (shorter > base + OUTLIER_LIMIT || longer < base - OUTLIER_LIMIT) return base;
        int delta = base < 128 ? longer - base : base - shorter;
        if (delta <= 0 || delta >= 160) return base;
        // Leave most of the contrast in the midtones intact.
        int weight = Math.min(Math.abs(base - 128) * 3 / 4, (160 - delta) * 2);
        int change = (weight * delta + 128) / 256;
        return base < 128 ? base + change : base - change;
    }

    // Prefer similar samples. Fade contributions out at moving edges,
    // clipped highlights or other large differences in the 8-bit YUV planes.
    static int combine(int base, int middle, int high) {
        int a = Math.max(0, OUTLIER_LIMIT - Math.abs(middle - base));
        int b = Math.max(0, OUTLIER_LIMIT - Math.abs(high - base));
        int weight = OUTLIER_LIMIT + a + b;
        return (base * OUTLIER_LIMIT + middle * a + high * b + weight / 2) / weight;
    }

    private static final class PlaneRow {
        private final ByteBuffer mBuffer;
        private final int mStart;
        private final int mRowStride;
        private final int mPixelStride;
        private final byte[] mBytes;

        PlaneRow(Image.Plane plane, int width) {
            mBuffer = plane.getBuffer().duplicate();
            mStart = mBuffer.position();
            mPixelStride = plane.getPixelStride();
            mRowStride = plane.getRowStride();
            mBytes = new byte[(width - 1) * mPixelStride + 1];
        }

        void read(int y) {
            mBuffer.position(mStart + y * mRowStride);
            mBuffer.get(mBytes);
        }

        int get(int x) { return mBytes[x * mPixelStride] & 0xff; }
    }

    // Use the actual dimensions and strides from the images above.
    @Override
    public void onResolutionUpdate(Size size) {}

    @Override
    public void onImageFormatUpdate(int format) {}

    // Postview is not advertised by this implementation.
    @Override
    public void onResolutionUpdate(Size size, Size postviewSize) {}

    @Override
    public void onPostviewOutputSurface(Surface surface) {}

    @Override
    public void processWithPostview(Map<Integer, Pair<Image, TotalCaptureResult>> frames,
            ProcessResultImpl callback, Executor executor) {
        throw new UnsupportedOperationException("No burst postview");
    }
}

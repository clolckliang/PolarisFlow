// Shared integer kernel. clipByte() and loadCell() are supplied by each backend.
// Grid fractions use 4 bits, samples and vectors 8 bits, time 12 bits.
int nearestDiv(int v, int d) {
    return v < 0 ? -((-v + d / 2) / d) : (v + d / 2) / d;
}
int sampleQ8(int src, int base, int stepSize, int x, int y) {
    x = clamp(x, 0, (width / stepSize - 1) * 256);
    y = clamp(y, 0, (height / stepSize - 1) * 256);
    int k = base + (y / 256) * width + (x / 256) * stepSize;
    int fx = x % 256, fy = y % 256;
    int right = fx == 0 ? 0 : stepSize;
    int below = fy == 0 ? 0 : width;
    int a = (256 - fx) * clipByte(src, k) + fx * clipByte(src, k + right);
    int b = (256 - fx) * clipByte(src, k + below) + fx * clipByte(src, k + below + right);
    return ((256 - fy) * a + fy * b + 128) / 256;
}
int warpByte(int k) {
    int luma = width * height;
    int stepSize = k < luma ? 1 : 2;
    int base = k < luma ? 0 : luma + k % 2;
    int x = ((k - base) % width) / stepSize, y = (k - base) / width;
    int cols = 1 + (max(0, width - 8) + stride - 1) / stride;
    int rows = 1 + (max(0, height - 8) + stride - 1) / stride;
    int gx = clamp(((2 * x + 1) * stepSize - 8) * (8 / stride), 0, (cols - 1) * 16);
    int gy = clamp(((2 * y + 1) * stepSize - 8) * (8 / stride), 0, (rows - 1) * 16);
    int dx = 0, dy = 0, sum = 0;
    for (int j = 0; j < 2; ++j) {
        int wy = j == 0 ? 16 - gy % 16 : gy % 16;
        for (int i = 0; i < 2; ++i) {
            int w = wy * (i == 0 ? 16 - gx % 16 : gx % 16);
            if (w == 0)
                continue;
            Projected m = loadCell((gy / 16 + j) * cols + gx / 16 + i);
            dx += w * m.x;
            dy += w * m.y;
            sum += w * m.weight;
        }
    }
    int a = clipByte(0, k), b = clipByte(1, k);
    int direct = a * 256 + nearestDiv((b - a) * phase, 16);
    if (sum == 0 || (dx == 0 && dy == 0))
        return (direct + 128) / 256;
    dx = nearestDiv(dx, sum * stepSize);
    dy = nearestDiv(dy, sum * stepSize);
    int left = sampleQ8(0, base, stepSize, x * 256 - nearestDiv(dx * phase, 4096),
                        y * 256 - nearestDiv(dy * phase, 4096));
    int right = sampleQ8(1, base, stepSize, x * 256 + nearestDiv(dx * (4096 - phase), 4096),
                         y * 256 + nearestDiv(dy * (4096 - phase), 4096));
    int warped = left + nearestDiv((right - left) * phase, 4096);
    // Prefer the unwarped temporal blend if alignment increases disagreement.
    int excess = max(0, (abs(left - right) + 128) / 256 - abs(a - b));
    int confidence = min(256, (sum + 32) / 64) * 144 / (144 + excess * excess);
    return (direct * (256 - confidence) + warped * confidence + 32768) / 65536;
}

package cc.bexerlmao.gazette.module.device.render;

import com.google.zxing.BarcodeFormat;
import cc.bexerlmao.gazette.module.device.entity.Scene;
import com.google.zxing.common.BitMatrix;
import com.google.zxing.qrcode.QRCodeWriter;
import lombok.RequiredArgsConstructor;
import lombok.extern.slf4j.Slf4j;
import org.springframework.stereotype.Service;

import javax.imageio.ImageIO;
import java.awt.*;
import java.awt.image.BufferedImage;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.security.MessageDigest;
import java.time.ZoneId;
import java.time.ZonedDateTime;
import java.time.format.DateTimeFormatter;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * 场景渲染器：静态底图 + DSL 动态元素 + 数据集 → 最终 1bpp 打包位图（墨水屏原始位图）。
 * 渲染只在服务端进行，设备端只消费最终位图与哈希。
 */
@Slf4j
@Service
@RequiredArgsConstructor
public class SceneRenderService {

    private static final int[] FONT_SIZES = {12, 16, 24, 32, 48};
    private static final Color BLACK = Color.BLACK;
    private static final Color WHITE = Color.WHITE;

    /** 规范色彩索引（服务端统一存储格式，最多 6 色） */
    private static final int C_BLACK = 0, C_WHITE = 1, C_RED = 2, C_YELLOW = 3, C_BLUE = 4, C_GREEN = 5;

    /** 规范色彩对应的预览 RGB */
    private static final int[] PREVIEW_RGB = {0x000000, 0xFFFFFF, 0xD03A3A, 0xE0C020, 0x2864C8, 0x2E8B44};

    /** 渲染结果：按场景位图定义方案编码后的位图 + 实际尺寸 + 协议格式标识 + 内容哈希 */
    public record Rendered(byte[] bitmap, int width, int height, String format, String hash) {
    }

    /**
     * 渲染场景。data 为变量数据集（点分命名空间的键值对，数组用于 chart 序列）。
     */
    public Rendered render(Scene scene, Map<String, Object> data) {
        BufferedImage canvas = renderCanvas(scene, data);
        BitmapEncoding enc = parseEncoding(scene);
        enc.setBits(resolveBits(enc)); // 位宽确定后 format 与打包逻辑保持一致
        int[] idx = quantize(canvas, enc); // 规范色彩索引 0-5
        byte[] bitmap = packCodes(idx, canvas.getWidth(), canvas.getHeight(), enc);
        return new Rendered(bitmap, canvas.getWidth(), canvas.getHeight(),
                enc.format(), sha256Hex(bitmap));
    }

    /** 位宽：优先取配置（1-4）；未配置时按最大颜色编码自动推导 */
    private int resolveBits(BitmapEncoding enc) {
        if (enc.getBits() != null) {
            return enc.bitsOr1();
        }
        int max = Math.max(
                Math.max(BitmapEncoding.parseCode(enc.getBlack()), BitmapEncoding.parseCode(enc.getWhite())),
                Math.max(Math.max(BitmapEncoding.parseCode(enc.getRed()), BitmapEncoding.parseCode(enc.getYellow())),
                        Math.max(BitmapEncoding.parseCode(enc.getBlue()), BitmapEncoding.parseCode(enc.getGreen()))));
        return Math.max(1, 32 - Integer.numberOfLeadingZeros(Math.max(max, 0)));
    }

    /** 浏览器预览用：规范色彩直接映射 RGB（黑/白/红/黄/蓝/绿），仅给人看，设备端不下发 PNG */
    public byte[] renderPreviewPng(Scene scene, Map<String, Object> data) {
        BufferedImage canvas = renderCanvas(scene, data);
        int[] idx = quantize(canvas, parseEncoding(scene));
        int[] rgb = new int[idx.length];
        for (int i = 0; i < idx.length; i++) {
            rgb[i] = PREVIEW_RGB[idx[i]];
        }
        BufferedImage out = new BufferedImage(canvas.getWidth(), canvas.getHeight(), BufferedImage.TYPE_INT_RGB);
        out.setRGB(0, 0, canvas.getWidth(), canvas.getHeight(), rgb, 0, canvas.getWidth());
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            ImageIO.write(out, "png", bos);
            return bos.toByteArray();
        } catch (Exception e) {
            throw new IllegalStateException("png encode failed", e);
        }
    }

    /** 从场景拆列拼装位图定义方案；未配置时按默认（1bpp/msb，黑=1 白=0，GxEPD2 风格） */
    private BitmapEncoding parseEncoding(Scene scene) {
        BitmapEncoding e = new BitmapEncoding();
        e.setBits(scene.getBitmapBits());
        e.setBitOrder(scene.getBitmapBitOrder());
        e.setBlack(defaultCode(scene.getBitmapBlack(), "1"));
        e.setWhite(defaultCode(scene.getBitmapWhite(), "0"));
        e.setRed(scene.getBitmapRed());
        e.setYellow(scene.getBitmapYellow());
        e.setBlue(scene.getBitmapBlue());
        e.setGreen(scene.getBitmapGreen());
        return e;
    }

    private String defaultCode(String code, String def) {
        return BitmapEncoding.parseCode(code) >= 0 ? code.trim().substring(0, 1) : def;
    }

    /**
     * 画布 → 规范色彩索引（服务端统一存储格式，0-5）：
     * 黑/白按感知灰度阈值二值化；红/黄/蓝/绿按色相判定，且仅在该色已配置编码时参与匹配。
     */
    private int[] quantize(BufferedImage src, BitmapEncoding enc) {
        boolean hasRed = BitmapEncoding.parseCode(enc.getRed()) >= 0;
        boolean hasYellow = BitmapEncoding.parseCode(enc.getYellow()) >= 0;
        boolean hasBlue = BitmapEncoding.parseCode(enc.getBlue()) >= 0;
        boolean hasGreen = BitmapEncoding.parseCode(enc.getGreen()) >= 0;
        int w = src.getWidth(), h = src.getHeight();
        int[] out = new int[w * h];
        int[] buf = new int[w];
        for (int y = 0; y < h; y++) {
            src.getRGB(0, y, w, 1, buf, 0, w);
            for (int x = 0; x < w; x++) {
                int rgb = buf[x];
                int r = rgb >> 16 & 0xFF, g = rgb >> 8 & 0xFF, b = rgb & 0xFF;
                if (hasRed && isRed(r, g, b)) {
                    out[y * w + x] = C_RED;
                } else if (hasYellow && isYellow(r, g, b)) {
                    out[y * w + x] = C_YELLOW;
                } else if (hasBlue && isBlue(r, g, b)) {
                    out[y * w + x] = C_BLUE;
                } else if (hasGreen && isGreen(r, g, b)) {
                    out[y * w + x] = C_GREEN;
                } else {
                    int gray = (r * 299 + g * 587 + b * 114) / 1000;
                    out[y * w + x] = gray < 128 ? C_BLACK : C_WHITE;
                }
            }
        }
        return out;
    }

    /** 红色：r 明显大于 g/b */
    private boolean isRed(int r, int g, int b) {
        return r > 150 && r - Math.max(g, b) > 60;
    }

    /** 黄色：r/g 都高且接近，b 明显低 */
    private boolean isYellow(int r, int g, int b) {
        return r > 150 && g > 140 && Math.abs(r - g) < 80 && Math.min(r, g) - b > 60;
    }

    /** 蓝色：b 明显大于 r/g */
    private boolean isBlue(int r, int g, int b) {
        return b > 130 && b - Math.max(r, g) > 40;
    }

    /** 绿色：g 明显大于 r/b */
    private boolean isGreen(int r, int g, int b) {
        return g > 110 && g - Math.max(r, b) > 40;
    }

    private BufferedImage renderCanvas(Scene scene, Map<String, Object> data) {
        int w = scene.getWidth() == null || scene.getWidth() <= 0 ? 128 : scene.getWidth();
        int h = scene.getHeight() == null || scene.getHeight() <= 0 ? 296 : scene.getHeight();
        BufferedImage canvas = new BufferedImage(w, h, BufferedImage.TYPE_INT_RGB);
        Graphics2D g = canvas.createGraphics();
        try {
            g.setColor(WHITE);
            g.fillRect(0, 0, w, h);
            drawBaseImage(g, scene.getBaseImage(), w, h);
            Map<String, Object> ds = data == null ? Map.of() : data;
            for (DslElement el : DslParser.parse(scene.getOverlayDsl())) {
                try {
                    drawElement(g, el, ds, w, h);
                } catch (Exception e) {
                    // 单个元素渲染失败不影响整屏
                    log.warn("element render failed: {}", el.getRaw(), e);
                }
            }
        } finally {
            g.dispose();
        }
        return canvas;
    }

    /* ------------------------------------------------------------ 元素分发 */

    private void drawElement(Graphics2D g, DslElement el, Map<String, Object> data, int cw, int ch) {
        switch (el.getType()) {
            case "text" -> drawText(g, el, data);
            case "datetime" -> drawDatetime(g, el, data);
            case "line" -> drawLine(g, el);
            case "polyline" -> drawPolyline(g, el);
            case "rect" -> drawRect(g, el);
            case "icon" -> drawIcon(g, el, data);
            case "qr" -> drawQr(g, el, data);
            case "chart" -> drawChart(g, el, data);
            default -> log.debug("unknown dsl element type: {}", el.getType());
        }
    }

    /* ------------------------------------------------------------ 基础元素 */

    private void drawBaseImage(Graphics2D g, byte[] baseImage, int cw, int ch) {
        if (baseImage == null || baseImage.length == 0) {
            return;
        }
        try {
            Image img = ImageIO.read(new ByteArrayInputStream(baseImage));
            if (img != null) {
                g.drawImage(img, 0, 0, cw, ch, null);
            }
        } catch (Exception e) {
            log.warn("base image draw failed", e);
        }
    }

    private Font font(DslElement el, int style) {
        int size = FONT_SIZES[Math.min(Math.max(parseInt(el.attr("font", "1"), 1) - 1, 0), FONT_SIZES.length - 1)];
        return new Font("SansSerif", style, size);
    }

    private void drawText(Graphics2D g, DslElement el, Map<String, Object> data) {
        String resolved = resolveText(el.getText(), data);
        if (resolved == null) {
            return; // 变量缺失则跳过，避免一个数据源故障毁掉整屏
        }
        g.setColor(BLACK);
        g.setFont(font(el, Font.PLAIN));
        FontMetrics fm = g.getFontMetrics();
        int x = el.x(), y = el.y();
        int lineH = fm.getHeight();
        for (String line : resolved.split("\\\\n")) {
            int tx = x;
            if ("center".equals(el.attr("align")) && el.getW() != null) {
                tx = x + (el.getW() - fm.stringWidth(line)) / 2;
            } else if ("right".equals(el.attr("align")) && el.getW() != null) {
                tx = x + el.getW() - fm.stringWidth(line);
            }
            g.drawString(line, tx, y + fm.getAscent());
            y += lineH;
        }
    }

    private void drawDatetime(Graphics2D g, DslElement el, Map<String, Object> data) {
        ZoneId zone = ZoneId.of(el.attr("tz", ZoneId.systemDefault().getId()));
        ZonedDateTime now = ZonedDateTime.now(zone);
        g.setColor(BLACK);
        g.setFont(font(el, Font.PLAIN));
        String text = now.format(DateTimeFormatter.ofPattern(toJavaPattern(el.attr("format", "%H:%M"))));
        g.drawString(text, el.x(), el.y() + g.getFontMetrics().getAscent());
    }

    private void drawLine(Graphics2D g, DslElement el) {
        List<Integer> c = el.getCoords();
        if (c.size() < 4) {
            return;
        }
        g.setColor(BLACK);
        g.setStroke(new BasicStroke(parseInt(el.attr("thickness", "1"), 1)));
        g.drawLine(c.get(0), c.get(1), c.get(2), c.get(3));
    }

    private void drawPolyline(Graphics2D g, DslElement el) {
        List<Integer> c = el.getCoords();
        if (c.size() < 4) {
            return;
        }
        g.setColor(BLACK);
        g.setStroke(new BasicStroke(parseInt(el.attr("thickness", "1"), 1)));
        for (int i = 2; i + 1 < c.size(); i += 2) {
            g.drawLine(c.get(i - 2), c.get(i - 1), c.get(i), c.get(i + 1));
        }
    }

    private void drawRect(Graphics2D g, DslElement el) {
        if (el.getW() == null || el.getH() == null) {
            return;
        }
        g.setColor(BLACK);
        if ("1".equals(el.attr("fill", "0"))) {
            g.fillRect(el.x(), el.y(), el.getW(), el.getH());
        } else {
            g.setStroke(new BasicStroke(parseInt(el.attr("thickness", "1"), 1)));
            g.drawRect(el.x(), el.y(), el.getW(), el.getH());
        }
    }

    /* ------------------------------------------------------------ 复合元素 */

    private void drawIcon(Graphics2D g, DslElement el, Map<String, Object> data) {
        String name = resolveText(el.attr("name"), data);
        if (name == null) {
            return; // 图标值缺失则跳过
        }
        int size = el.getW() != null ? el.getW() : parseInt(el.attr("size", "16"), 16);
        int h = el.getH() != null ? el.getH() : size;
        // v1：图标集未内置，画占位框 + 名称缩写；接入图标集后替换为位图绘制
        g.setColor(BLACK);
        g.drawRect(el.x(), el.y(), size, h);
        g.setFont(new Font("SansSerif", Font.PLAIN, Math.min(12, size)));
        g.drawString(name, el.x() + 2, el.y() + h - 3);
    }

    private void drawQr(Graphics2D g, DslElement el, Map<String, Object> data) {
        String payload = resolveText(el.getText(), data);
        if (payload == null) {
            return;
        }
        try {
            int size = el.getW() != null ? Math.min(el.getW(), el.getH() == null ? el.getW() : el.getH()) : 64;
            BitMatrix matrix = new QRCodeWriter()
                    .encode(payload, BarcodeFormat.QR_CODE, size, size);
            int cell = parseInt(el.attr("cell", "1"), 1);
            int x = el.x(), y = el.y();
            g.setColor(BLACK);
            for (int mx = 0; mx < matrix.getWidth(); mx++) {
                for (int my = 0; my < matrix.getHeight(); my++) {
                    if (matrix.get(mx, my)) {
                        g.fillRect(x + mx * cell, y + my * cell, cell, cell);
                    }
                }
            }
        } catch (Exception e) {
            log.warn("qr render failed: {}", payload, e);
        }
    }

    /**
     * 图表（折线/柱状）。序列数据点来自数据集数组：
     * chart x,y,w,h type=line series=a,b [title=] [title-pos=top/bottom] [x-label=] [y-label=]
     *   [x-ticks=变量] [y-min=] [y-max=] [points=24] [color=black/red] [point-labels=none/3/all]
     *
     * 版式（文字一律 1x 点阵渲染：标题/轴含义走 pixel-font.json 主字库，数字走 3x5 微字库，
     * 与前端预览 PixelText 同源同版式，不发糊）：
     * - 顶行：标题(左，主字库) + y 轴含义(右，主字库) + y 上限(右端，微字库)，底线对齐；
     * - 绘图区：水平虚线网格（50%，高度足够时加 25%/75%）+ 底部实线基线；
     * - 折线：1px 折线 + 2x2 数据点方块，序列颜色可配（color=red 时画红色，
     *   设备位图未启用红色通道时自动落回黑色）；
     * - 点标注：point-labels=3 每 3 个点 / all 每个点，在数据点上方以微字库标具体用量，过密自动抽稀；
     * - 底行：x 轴含义(左，主字库) + x-ticks 刻度(微字库，最多 4 个取样、对齐数据点位置；
     *   标明 x 轴含义后自动去「月」后缀) + y 下限(右端，微字库)；
     * - 标题位置 title-pos=top（默认，顶行左侧）/ bottom（底行下方）；
     * - 太矮/太窄时自动降级：去标题 → 去轴含义/刻度 → 只留上下限 → 纯图形；
     * - points=N 时按 N 个槽位布局：数据不足 N 时左对齐、右侧留白（空缺月份等场景）；
     * - title/x-label/y-label 支持 {变量}。
     */
    private void drawChart(Graphics2D g, DslElement el, Map<String, Object> data) {
        if (el.getW() == null || el.getH() == null) {
            return;
        }
        String[] seriesNames = el.attr("series", "").split(",");
        if (seriesNames.length == 0 || seriesNames[0].isBlank()) {
            return;
        }
        int points = parseInt(el.attr("points", "0"), 0);
        Map<String, double[]> series = new HashMap<>();
        double min = Double.POSITIVE_INFINITY, max = Double.NEGATIVE_INFINITY;
        for (String name : seriesNames) {
            double[] values = readSeries(data, name.trim());
            if (values == null) {
                return; // 任一序列缺失则跳过整个图表
            }
            if (points > 0 && values.length > points) {
                double[] tail = new double[points];
                System.arraycopy(values, values.length - points, tail, 0, points);
                values = tail;
            }
            for (double v : values) {
                min = Math.min(min, v);
                max = Math.max(max, v);
            }
            series.put(name.trim(), values);
        }
        if (min == Double.POSITIVE_INFINITY) {
            return;
        }

        String type = el.attr("type", "line");
        if ("pie".equals(type)) {
            drawPie(g, el, series, data);
            return;
        }

        double yMin = el.attr("y-min") != null ? Double.parseDouble(el.attr("y-min")) : min;
        double yMax = el.attr("y-max") != null ? Double.parseDouble(el.attr("y-max")) : max;
        if (yMax - yMin < 1e-9) {
            yMax = yMin + 1;
        }

        int x = el.x(), y = el.y(), w = el.getW(), h = el.getH();

        String title = resolveText(el.attr("title"), data);
        String xLabel = resolveText(el.attr("x-label"), data);
        String yLabel = resolveText(el.attr("y-label"), data);
        String[] tickLabels = readLabels(data, el.attr("x-ticks"));
        // 标明 x 轴含义后刻度去「月」后缀：轴含义已标注，刻度只留小一号数字
        if (xLabel != null && !xLabel.isBlank()) {
            for (int i = 0; i < tickLabels.length; i++) {
                if (tickLabels[i].endsWith("月")) {
                    tickLabels[i] = tickLabels[i].substring(0, tickLabels[i].length() - 1);
                }
            }
        }
        boolean titleBottom = "bottom".equals(el.attr("title-pos", "top"));
        String yMaxS = compact(yMax);
        String yMinS = compact(yMin);
        int yMaxW = PixelText.microWidth(yMaxS);
        int yMinW = PixelText.microWidth(yMinS);
        int MH = 5; // 微字库行高

        // 文字一律 1x 点阵（主字库 + 微字库），与前端预览同一版式，不发糊
        PixelText.Buf tBuf = title != null ? PixelText.render(title) : null;
        PixelText.Buf xlBuf = xLabel != null ? PixelText.render(xLabel) : null;
        PixelText.Buf ylBuf = yLabel != null ? PixelText.render(yLabel) : null;
        // 标题太宽放不下 → 去标题（绝不缩放，避免发糊）
        if (tBuf != null && !titleBottom
                && tBuf.width() > w - yMaxW - 2 - (ylBuf != null ? ylBuf.width() : 0) - 4) {
            tBuf = null;
        }
        int titleH = tBuf != null ? tBuf.height() : 0;
        int topBand = Math.max(Math.max(titleBottom ? 0 : titleH, ylBuf != null ? ylBuf.height() : 0), MH);
        int bottomBand = Math.max(xlBuf != null ? xlBuf.height() : 0, MH);
        int titleBottomH = titleBottom && tBuf != null ? titleH : 0;
        int plotTop = y + topBand + 1;
        int plotBottom = y + h - 1 - bottomBand - titleBottomH;
        if (plotBottom - plotTop < 4) {
            // 太矮：去标题/轴含义，仅保留上下限（微字库）；再不够则纯图形
            tBuf = null;
            xlBuf = null;
            ylBuf = null;
            titleBottomH = 0;
            topBand = MH;
            bottomBand = MH;
            plotTop = y + topBand + 1;
            plotBottom = y + h - 1 - bottomBand;
            if (plotBottom - plotTop < 4) {
                topBand = 0;
                bottomBand = 0;
                plotTop = y + 1;
                plotBottom = y + h - 1;
            }
        }
        int plotH = Math.max(3, plotBottom - plotTop);

        g.setColor(BLACK);
        // 顶行：标题(左) + y 轴含义(右，主字库) + y 上限(右端，微字库)，底线对齐
        if (!titleBottom && tBuf != null) {
            PixelText.draw(g, tBuf, x, y + topBand - titleH, 1);
        }
        if (ylBuf != null) {
            PixelText.draw(g, ylBuf, x + w - yMaxW - 2 - ylBuf.width(), y + topBand - ylBuf.height(), 1);
        }
        PixelText.drawMicro(g, yMaxS, x + w, y + topBand - MH, 1, 'R');

        // 水平虚线网格：50%；绘图区足够高时再加 25%/75%；底部实线基线
        for (double f : (plotH >= 16 ? new double[]{0.25, 0.5, 0.75} : new double[]{0.5})) {
            int gy = plotTop + (int) Math.round(plotH * f);
            for (int px = x; px < x + w; px += 2) {
                g.fillRect(px, gy, 1, 1);
            }
        }
        g.fillRect(x, plotBottom, w, 1);

        int count = series.values().iterator().next().length;
        // points=N 槽位布局：数据不足时左对齐、右侧留白
        int slots = points > 0 ? Math.max(points, count) : count;
        int pad = 2;
        int[] xs = new int[count];
        for (int i = 0; i < count; i++) {
            xs[i] = slots <= 1 ? x + pad : x + pad + Math.round(i * (float) (w - pad * 2) / (slots - 1));
        }

        // 序列颜色可配：color=red 时画红色（设备未启用红色通道时量化自动落回黑色）
        Color seriesColor = "red".equalsIgnoreCase(el.attr("color", "black"))
                ? new Color(0xD03A3A)
                : BLACK;
        double[] firstValues = series.values().iterator().next();
        int[] ys = new int[count];
        for (int i = 0; i < count; i++) {
            ys[i] = plotTop + (int) Math.round((yMax - firstValues[i]) / (yMax - yMin) * (plotH - 1));
        }
        g.setColor(seriesColor);
        if ("bar".equals(type)) {
            int barW = Math.max(1, w / Math.max(slots, 1) - 1);
            for (int i = 0; i < count; i++) {
                int bx = slots == 1 ? x + pad : x + pad + i * (w - pad * 2) / slots;
                g.fillRect(bx, ys[i], barW, Math.max(plotBottom - ys[i], 0));
            }
        } else {
            for (int i = 1; i < count; i++) {
                g.drawLine(xs[i - 1], ys[i - 1], xs[i], ys[i]);
            }
            for (int i = 0; i < count; i++) { // 数据点：2x2 方块
                g.fillRect(xs[i] - 1, ys[i] - 1, 2, 2);
            }
        }

        // 点标注（token 用量）：point-labels = none / 3（每 3 个点）/ all；过密自动抽稀
        String pl = el.attr("point-labels", "none");
        if (!"none".equals(pl) && plotH >= 8) {
            int step0 = "all".equals(pl) ? 1 : 3;
            int need = yMaxW + 3;
            int gap = count > 1 ? (w - pad * 2) / (count - 1) : w;
            int step = step0;
            while (step * gap < need && step + step0 <= count) {
                step += step0;
            }
            g.setColor(BLACK);
            for (int i = 0; i < count; i += step) {
                PixelText.drawMicro(g, compact(firstValues[i]), xs[i], ys[i] - MH - 2, 1, 'C');
            }
        }

        // 底行：x 轴含义(左，主字库) + 刻度(微字库，对齐数据点，避开两端) + y 下限(右端)
        g.setColor(BLACK);
        int bandTop = plotBottom + 2;
        if (xlBuf != null) {
            PixelText.draw(g, xlBuf, x, bandTop + bottomBand - xlBuf.height(), 1);
        }
        if (tickLabels.length > 0) {
            int ticks = Math.min(4, tickLabels.length);
            int leftEdge = x + (xlBuf != null ? xlBuf.width() + 4 : 0);
            int rightEdge = x + w - yMinW - 4;
            if (rightEdge - leftEdge > 10) {
                for (int t = 0; t < ticks; t++) {
                    int idx = Math.round(t * (float) (Math.min(count, tickLabels.length) - 1) / Math.max(ticks - 1, 1));
                    if (idx >= count) {
                        continue;
                    }
                    PixelText.drawMicro(g, tickLabels[idx], xs[idx], bandTop + bottomBand - MH, 1, 'C');
                }
            }
        }
        PixelText.drawMicro(g, yMinS, x + w, bandTop + bottomBand - MH, 1, 'R');

        // 标题在下：单独一行
        if (titleBottom && tBuf != null) {
            PixelText.draw(g, tBuf, x, y + h - titleH, 1);
        }
    }

    /**
     * 饼图（type=pie）：所有序列点按总和占比画扇区（圆环设计，内圈挖空），1bpp 下用 2° 白隙区分相邻扇区。
     * 标题固定顶部（主字库 1x + 下划线，太宽自动去标题）；占比 ≥12% 的扇区在圆外用 3x5 微字库
     * 标百分比：左右分侧、同侧垂直错开，并用引线连到扇区中点，字不重叠也不压进扇区；
     * 组件太小放不下标注时自动退化为只画圆环。数据全为 0/空缺时画外圈 + “无数据”提示。
     * chart x,y,w,h type=pie series=a,b
     */
    private void drawPie(Graphics2D g, DslElement el, Map<String, double[]> series, Map<String, Object> data) {
        int x = el.x(), y = el.y(), w = el.getW(), h = el.getH();
        double total = 0;
        List<Double> values = new ArrayList<>();
        for (double[] s : series.values()) {
            for (double v : s) {
                if (v > 0) {
                    values.add(v);
                    total += v;
                }
            }
        }
        g.setColor(BLACK);
        // 标题：主字库 1x + 下划线；太宽放不下 → 去标题（绝不缩放，避免发糊）
        String title = resolveText(el.attr("title"), data);
        PixelText.Buf tBuf = title != null ? PixelText.render(title) : null;
        if (tBuf != null && tBuf.width() > w) {
            tBuf = null;
        }
        int titleH = tBuf != null ? tBuf.height() + 1 : 0;
        int areaTop = y + titleH;
        int areaH = Math.max(4, h - titleH);
        int cx = x + w / 2;
        int cy = areaTop + areaH / 2;
        if (total <= 0 || values.isEmpty()) {
            // 空缺/全零：外圈 + 提示，而不是整块消失
            int r0 = Math.max(2, Math.min(w, areaH) / 2 - 1);
            g.drawOval(cx - r0, cy - r0, r0 * 2, r0 * 2);
            if (tBuf != null) {
                PixelText.draw(g, tBuf, x, y, 1);
                g.fillRect(x, y + tBuf.height(), w, 1);
            }
            PixelText.Buf tip = PixelText.render("无数据");
            if (tip != null) {
                PixelText.draw(g, tip, cx - tip.width() / 2, cy - tip.height() / 2, 1);
            }
            return;
        }
        if (tBuf != null) {
            PixelText.draw(g, tBuf, x, y, 1);
            g.fillRect(x, y + tBuf.height(), w, 1);
        }

        int MARGIN = PixelText.microWidth("100%") + 10; // 百分比标注 + 引线边距
        // 半径：左右需留标注边距，上下只需 2px（标注沿左右两侧分布）
        int r = Math.max(4, Math.min(w / 2 - MARGIN, areaH / 2 - 2));
        boolean labelsOn = r >= 8;
        if (!labelsOn) {
            r = Math.max(2, Math.min(w, areaH) / 2 - 1);
        }
        int ring = Math.max(3, r / 3);
        int r0 = Math.max(1, r - ring);
        Color pieFill = "red".equalsIgnoreCase(el.attr("color", "black")) ? new Color(0xD03A3A) : BLACK;

        // 扇区：从 12 点方向顺时针，2° 白隙；Java fillArc 角逆时针（0=3 点方向）→ φ = 90° − θ − sweep
        int deg = 0;
        for (double v : values) {
            int sweep = (int) Math.round(v / total * 360);
            if (sweep >= 3) {
                g.setColor(pieFill);
                g.fillArc(cx - r, cy - r, r * 2, r * 2, 90 - deg - sweep + 1, sweep - 2);
            }
            deg += sweep;
        }
        // 内圈挖空成环 + 内外圈描边
        g.setColor(WHITE);
        g.fillOval(cx - r0, cy - r0, r0 * 2, r0 * 2);
        g.setColor(BLACK);
        g.drawOval(cx - r, cy - r, r * 2, r * 2);
        g.drawOval(cx - r0, cy - r0, r0 * 2, r0 * 2);
        if (!labelsOn) {
            return;
        }

        // 圆外百分比标注（微字库）：按扇区中点角左右分侧，同侧垂直错开（间隔 ≥ 行高）不重叠
        List<double[]> labeled = new ArrayList<>(); // {θ（顺时针自 12 点）, pct}
        List<String> texts = new ArrayList<>();
        deg = 0;
        for (double v : values) {
            double sweep = v / total * 360;
            if (v / total >= 0.12) {
                labeled.add(new double[]{deg + sweep / 2, v / total});
                texts.add(Math.round(v / total * 100) + "%");
            }
            deg += sweep;
        }
        int lineH = 5 + 2;
        int n = labeled.size();
        boolean[] right = new boolean[n];
        int[] labelY = new int[n];
        for (int i = 0; i < n; i++) {
            double th = Math.toRadians(labeled.get(i)[0]);
            right[i] = Math.sin(th) >= 0;
            // 标签顶端首选：扇区中点在圆外延伸处的 y（屏幕坐标 y = cy − cosθ·r）
            labelY[i] = (int) Math.round(cy - Math.cos(th) * (r + 3)) - lineH / 2;
        }
        for (boolean side : new boolean[]{true, false}) { // 先右侧后左侧
            List<Integer> sideIdx = new ArrayList<>();
            for (int i = 0; i < n; i++) {
                if (right[i] == side) {
                    sideIdx.add(i);
                }
            }
            sideIdx.sort((a, b) -> labelY[a] - labelY[b]);
            int prevBottom = areaTop - 1;
            for (int i : sideIdx) {
                int top = Math.max(labelY[i], prevBottom + 1); // 向下错开，避免重叠
                top = Math.min(top, areaTop + areaH - lineH); // 不越出组件底部
                labelY[i] = top;
                prevBottom = top + lineH - 1;
            }
        }
        // 引线（逐点描画，1bpp 无抗锯齿）+ 标签
        for (int i = 0; i < n; i++) {
            double th = Math.toRadians(labeled.get(i)[0]);
            String label = texts.get(i);
            int yc = labelY[i] + 5 / 2;
            int ex = right[i] ? cx + r + 2 : cx - r - 2; // 引线肘点（圆外 2px）
            int x0 = cx + (int) Math.round(Math.sin(th) * r);
            int y0 = cy - (int) Math.round(Math.cos(th) * r);
            drawLeader(g, x0, y0, ex, yc);
            if (right[i]) {
                PixelText.drawMicro(g, label, ex + 3, labelY[i], 1, 'L');
            } else {
                PixelText.drawMicro(g, label, ex - 3, labelY[i], 1, 'R');
            }
        }
    }

    /** 引线：逐点描画（1bpp 位图无抗锯齿，与前端预览一致） */
    private void drawLeader(Graphics2D g, int x0, int y0, int x1, int y1) {
        int dx = Math.abs(x1 - x0);
        int dy = Math.abs(y1 - y0);
        int steps = Math.max(dx, dy);
        if (steps == 0) {
            g.fillRect(x0, y0, 1, 1);
            return;
        }
        for (int i = 0; i <= steps; i++) {
            int px = x0 + Math.round((x1 - x0) * i / (float) steps);
            int py = y0 + Math.round((y1 - y0) * i / (float) steps);
            g.fillRect(px, py, 1, 1);
        }
    }

    /* ------------------------------------------------------------ 工具 */

    /** 读取数据集中的标签数组（x-ticks=变量路径 → ["2025-01", ...]） */
    private String[] readLabels(Map<String, Object> data, String path) {
        if (path == null || path.isBlank()) {
            return new String[0];
        }
        Object v = lookup(data, path.trim());
        if (v instanceof List<?> list) {
            return list.stream().map(String::valueOf).toArray(String[]::new);
        }
        return new String[0];
    }

    /** 紧凑数字：1234567 → 1.2M，12345 → 12.3k，其余取整 */
    private String compact(double v) {
        double a = Math.abs(v);
        if (a >= 1_000_000) {
            return String.format("%.1fM", v / 1_000_000);
        }
        if (a >= 1_000) {
            return String.format("%.1fk", v / 1_000);
        }
        return String.valueOf(Math.round(v));
    }

    /** 点分路径取值：weather.temp → data.get("weather").get("temp") */
    @SuppressWarnings("unchecked")
    private Object lookup(Map<String, Object> data, String path) {
        Object cur = data;
        for (String part : path.split("\\.")) {
            if (!(cur instanceof Map<?, ?> m) || !m.containsKey(part)) {
                return null;
            }
            cur = m.get(part);
        }
        return cur;
    }

    /** 替换 {变量}；任一变量缺失返回 null（调用方跳过该元素） */
    private String resolveText(String template, Map<String, Object> data) {
        if (template == null) {
            return null;
        }
        StringBuilder sb = new StringBuilder();
        int i = 0;
        while (true) {
            int l = template.indexOf('{', i);
            if (l < 0) {
                sb.append(template, i, template.length());
                break;
            }
            int r = template.indexOf('}', l + 1);
            if (r < 0) {
                sb.append(template, i, template.length());
                break;
            }
            sb.append(template, i, l);
            Object v = lookup(data, template.substring(l + 1, r));
            if (v == null) {
                return null;
            }
            sb.append(v);
            i = r + 1;
        }
        return sb.toString();
    }

    @SuppressWarnings("unchecked")
    private double[] readSeries(Map<String, Object> data, String key) {
        Object v = lookup(data, key);
        if (v instanceof List<?> list) {
            return list.stream().mapToDouble(n -> ((Number) n).doubleValue()).toArray();
        }
        if (v instanceof Number n) {
            return new double[]{n.doubleValue()};
        }
        return null;
    }

    private String toJavaPattern(String fmt) {
        return fmt.replace("%Y", "yyyy").replace("%m", "MM").replace("%d", "dd")
                .replace("%H", "HH").replace("%M", "mm").replace("%S", "ss");
    }

    private int parseInt(String s, int def) {
        try {
            return Integer.parseInt(s.trim());
        } catch (Exception e) {
            return def;
        }
    }

    /* ------------------------------------------------------------ 位图定义方案编码 */

    /**
     * 规范色彩索引 → 目标单片机位图：
     * 每像素按其颜色的编码（code）写入 bits 位（1-4），行优先紧缩，行宽补齐到整字节；
     * bitOrder 决定字节内位序（msb/lsb），像素可能跨字节。
     */
    private byte[] packCodes(int[] idx, int w, int h, BitmapEncoding enc) {
        int[] codes = {
                BitmapEncoding.parseCode(enc.getBlack()),
                BitmapEncoding.parseCode(enc.getWhite()),
                BitmapEncoding.parseCode(enc.getRed()),
                BitmapEncoding.parseCode(enc.getYellow()),
                BitmapEncoding.parseCode(enc.getBlue()),
                BitmapEncoding.parseCode(enc.getGreen())
        };
        // 黑白编码兑底（parseEncoding 已保证非负，这里防御）
        if (codes[C_BLACK] < 0) codes[C_BLACK] = 1;
        if (codes[C_WHITE] < 0) codes[C_WHITE] = 0;

        // 位宽已由 resolveBits 确定并写入 enc
        int bits = enc.bitsOr1();

        int stride = (w * bits + 7) / 8;
        byte[] out = new byte[stride * h];
        boolean lsb = enc.isLsb();
        int mask = (1 << bits) - 1;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int code = codes[idx[y * w + x]] & mask;
                int off = (x * bits) % 8;             // 字节内位偏移
                int byteIdx = y * stride + (x * bits) / 8;
                if (lsb) {
                    if (off + bits <= 8) {
                        out[byteIdx] |= (byte) (code << off);
                    } else {
                        int first = 8 - off;
                        out[byteIdx] |= (byte) ((code & ((1 << first) - 1)) << off);
                        out[byteIdx + 1] |= (byte) (code >>> first);
                    }
                } else {
                    if (off + bits <= 8) {
                        out[byteIdx] |= (byte) (code << (8 - off - bits));
                    } else {
                        int first = 8 - off;
                        out[byteIdx] |= (byte) (code >>> (bits - first));
                        int rest = bits - first;
                        out[byteIdx + 1] |= (byte) ((code & ((1 << rest) - 1)) << (8 - rest));
                    }
                }
            }
        }
        return out;
    }

    private String sha256Hex(byte[] bytes) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] digest = md.digest(bytes);
            StringBuilder sb = new StringBuilder(digest.length * 2);
            for (byte b : digest) {
                sb.append("%02x".formatted(b));
            }
            return sb.toString();
        } catch (Exception e) {
            throw new IllegalStateException("sha256 failed", e);
        }
    }
}

package cc.bexerlmao.gazette.module.device.render;

import com.fasterxml.jackson.databind.JsonNode;
import com.fasterxml.jackson.databind.ObjectMapper;

import java.awt.Graphics2D;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * 点阵文字渲染器（服务端图表/饼图文字专用，与前端 library/font.ts、micro-font.ts 同源同版式）：
 * - 主字库：resources/font/pixel-font.json（16px 网格，由 tools/fontgen_bdf.py 生成），
 *   绘制前裁掉上下空行，与前端 textToBuffer 完全一致；
 * - 微字库：内置 3x5 数字/符号（刻度、y 轴上下限、点标注、百分比），比主字库小一号；
 * - 均按 1x 点阵绘制（scale 倍数），栅格锐利不糊，保证服务端渲染与前端预览一致。
 */
public final class PixelText {

    private PixelText() {
    }

    /** 一段文字的点阵：rows 为 '#'/'.' 行文本，width/height 为点阵尺寸（含字间距） */
    public record Buf(List<String> rows, int width, int height) {
    }

    private static volatile Map<String, List<String>> glyphs;

    private static Map<String, List<String>> glyphs() {
        Map<String, List<String>> g = glyphs;
        if (g == null) {
            synchronized (PixelText.class) {
                if (glyphs == null) {
                    Map<String, List<String>> m = new HashMap<>();
                    try (InputStream in = PixelText.class.getResourceAsStream("/font/pixel-font.json")) {
                        if (in != null) {
                            ObjectMapper mapper = new ObjectMapper();
                            JsonNode root = mapper.readTree(in);
                            root.get("glyphs").fields().forEachRemaining(e -> {
                                List<String> rows = new ArrayList<>();
                                e.getValue().forEach(n -> rows.add(n.asText()));
                                m.put(e.getKey(), rows);
                            });
                        }
                    } catch (Exception e) {
                        // 字库加载失败时保持空表：缺失字形直接跳过，不阻塞渲染
                    }
                    glyphs = m;
                }
                g = glyphs;
            }
        }
        return g;
    }

    /** 主字库渲染：文本 → 点阵（裁掉上下空行，与前端 textToBuffer 一致）；无可渲染内容返回 null */
    public static Buf render(String text) {
        if (text == null || text.isEmpty()) {
            return null;
        }
        String[] grid = new String[16];
        java.util.Arrays.fill(grid, "");
        int w = 0;
        Map<String, List<String>> g = glyphs();
        int i = 0;
        while (i < text.length()) {
            int cp = text.codePointAt(i);
            String ch = new String(Character.toChars(cp));
            i += ch.length();
            List<String> glyph = g.get(ch);
            if (glyph == null || glyph.isEmpty() || glyph.get(0).isEmpty()) {
                continue; // 缺失字形跳过（与前端一致）
            }
            int gw = glyph.get(0).length();
            for (int y = 0; y < 16; y++) {
                grid[y] += (y < glyph.size() ? glyph.get(y) : ".".repeat(gw)) + ".";
            }
            w += gw + 1;
        }
        if (w == 0) {
            return null;
        }
        int top = 0;
        int bottom = 15;
        while (top < bottom && !grid[top].contains("#")) {
            top++;
        }
        while (bottom > top && !grid[bottom].contains("#")) {
            bottom--;
        }
        List<String> rows = new ArrayList<>();
        for (int y = top; y <= bottom; y++) {
            rows.add(grid[y]);
        }
        return new Buf(rows, w, rows.size());
    }

    /** 主字库绘制（左上角对齐 ox,oy；scale 为整数倍，1x 即原始点阵） */
    public static void draw(Graphics2D g, Buf buf, int ox, int oy, int scale) {
        for (int r = 0; r < buf.rows().size(); r++) {
            String row = buf.rows().get(r);
            for (int c = 0; c < row.length(); c++) {
                if (row.charAt(c) == '#') {
                    g.fillRect(ox + c * scale, oy + r * scale, scale, scale);
                }
            }
        }
    }

    /** 微字库 3x5 点阵（缺失字形跳过）；无可渲染内容返回 null */
    public static Buf micro(String text) {
        if (text == null || text.isEmpty()) {
            return null;
        }
        String[] grid = new String[5];
        java.util.Arrays.fill(grid, "");
        int w = 0;
        for (int i = 0; i < text.length(); ) {
            int cp = text.codePointAt(i);
            String ch = new String(Character.toChars(cp));
            i += ch.length();
            String[] glyph = MICRO.get(ch);
            if (glyph == null) {
                continue;
            }
            int gw = glyph[0].length();
            for (int y = 0; y < 5; y++) {
                grid[y] += glyph[y] + ".";
            }
            w += gw + 1;
        }
        if (w == 0) {
            return null;
        }
        List<String> rows = new ArrayList<>();
        for (String row : grid) {
            rows.add(row);
        }
        return new Buf(rows, w, 5);
    }

    public static int microWidth(String text) {
        Buf b = micro(text);
        return b == null ? 0 : b.width();
    }

    /**
     * 微字库绘制。align：'L' 左对齐（ox 为左端）/ 'R' 右对齐（ox 为右端）/ 'C' 居中（ox 为中心）。
     */
    public static void drawMicro(Graphics2D g, String text, int ox, int oy, int scale, char align) {
        Buf b = micro(text);
        if (b == null) {
            return;
        }
        int px = switch (align) {
            case 'R' -> ox - b.width();
            case 'C' -> ox - b.width() / 2;
            default -> ox;
        };
        draw(g, b, px, oy, scale);
    }

    /** 3x5 微字库：数字 + 常用符号（与前端 micro-font.ts 字表一致） */
    private static final Map<String, String[]> MICRO = new HashMap<>();

    static {
        MICRO.put("0", new String[]{"###", "#.#", "#.#", "#.#", "###"});
        MICRO.put("1", new String[]{".#.", "##.", ".#.", ".#.", "###"});
        MICRO.put("2", new String[]{"###", "..#", "###", "#..", "###"});
        MICRO.put("3", new String[]{"###", "..#", ".##", "..#", "###"});
        MICRO.put("4", new String[]{"#.#", "#.#", "###", "..#", "..#"});
        MICRO.put("5", new String[]{"###", "#..", "###", "..#", "###"});
        MICRO.put("6", new String[]{"###", "#..", "###", "#.#", "###"});
        MICRO.put("7", new String[]{"###", "..#", "..#", ".#.", ".#."});
        MICRO.put("8", new String[]{"###", "#.#", "###", "#.#", "###"});
        MICRO.put("9", new String[]{"###", "#.#", "###", "..#", "###"});
        MICRO.put(".", new String[]{".", ".", ".", ".", "#"});
        MICRO.put("%", new String[]{"#.#", "..#", ".#.", "#..", "#.#"});
        MICRO.put("-", new String[]{"...", "...", "###", "...", "..."});
        MICRO.put("+", new String[]{"...", ".#.", "###", ".#.", "..."});
        MICRO.put(":", new String[]{".", "#", ".", "#", "."});
        MICRO.put("k", new String[]{"#.#", "#.#", "##.", "#.#", "#.#"});
        MICRO.put("M", new String[]{"#.#", "###", "#.#", "#.#", "#.#"});
    }
}

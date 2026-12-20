/* McNatives: the native libraries Minecraft loads besides LWJGL's core
 * (scripts/tests/t_mcnatives.py).
 *
 * Minecraft 26.1 brings LWJGL's FreeType and jemalloc bindings and JNA
 * in its jars, and the native libraries under them for every system
 * but ThreadOS, which loads none: java carries FreeType, jemalloc and
 * JNA's jnidispatch (the Makefile's `make java`). This program uses
 * each as Minecraft does, started as its launcher starts it, and says
 * what it got; the test holds that to what the same libraries, or
 * another reading of the same files, give on the machine that runs
 * it. Arguments: a TrueType font, a BDF font, and the part to run
 * (freetype, jemalloc, jna or all); the directory the launcher's
 * natives go to is java.library.path, as the launcher gives it.
 *
 * FreeType: every function LWJGL binds, the release, a face and its
 * characters through FreeType's cache (FTC_*, which the JDK's own copy
 * of FreeType leaves out), glyph outlines in font units, glyphs drawn
 * unhinted - Minecraft's text - and a BDF font (a driver the JDK's copy
 * leaves out as well).
 *
 * jemalloc: LWJGL's allocator, its version, its arenas, its size
 * classes, an aligned block, its statistics, and four threads
 * allocating at once through MemoryUtil, as the game does.
 *
 * JNA: its version and its native half's, where that came from (not a
 * file unpacked from a jar), and calls into the C library in java:
 * getpid, snprintf with variable arguments, qsort calling back into
 * Java, uname into a Structure, errno, a string in native Memory.
 */

import java.io.File;
import java.lang.reflect.Field;
import java.lang.reflect.Modifier;
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Random;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

import com.sun.jna.Callback;
import com.sun.jna.LastErrorException;
import com.sun.jna.Library;
import com.sun.jna.Memory;
import com.sun.jna.Native;
import com.sun.jna.Pointer;
import com.sun.jna.Structure;

import org.lwjgl.PointerBuffer;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.system.MemoryUtil;
import org.lwjgl.system.jemalloc.JEmalloc;
import org.lwjgl.util.freetype.FTC_Face_Requester;
import org.lwjgl.util.freetype.FT_Bitmap;
import org.lwjgl.util.freetype.FT_Face;
import org.lwjgl.util.freetype.FT_GlyphSlot;
import org.lwjgl.util.freetype.FT_Outline;
import org.lwjgl.util.freetype.FT_Vector;
import org.lwjgl.util.freetype.FreeType;

import static org.lwjgl.system.MemoryUtil.*;
import static org.lwjgl.util.freetype.FreeType.*;

public class McNatives {
    // The characters whose glyphs are compared, and the size they are
    // drawn at
    static final String OUTLINED = "ga@R";
    static final String DRAWN = "gR";
    static final int PIXELS = 48;

    static void say(String s) {
        System.out.println("[mcnatives] " + s);
        System.out.flush();
    }

    static String hex(ByteBuffer b, int width, int rows, int pitch) {
        StringBuilder sb = new StringBuilder();
        for (int y = 0; y < rows; y++)
            for (int x = 0; x < width; x++)
                sb.append(String.format("%02x", b.get(y * pitch + x) & 0xff));
        return sb.toString();
    }

    // Of the function pointers LWJGL looked up when the binding loaded,
    // how many it found: a required one missing stops the class loading
    static String bound(Class<?> functions) throws Exception {
        int all = 0, found = 0;
        for (Field f : functions.getDeclaredFields()) {
            if (!Modifier.isStatic(f.getModifiers()) || f.getType() != long.class)
                continue;
            all++;
            if (f.getLong(null) != 0)
                found++;
        }
        return found + " " + all;
    }

    static void ok(int err, String what) {
        if (err != 0)
            throw new IllegalStateException(what + " failed: FreeType error " + err);
    }

    static void freetype(String ttf, String bdf) throws Exception {
        say("freetype functions " + bound(FreeType.Functions.class));
        try (MemoryStack s = MemoryStack.stackPush()) {
            PointerBuffer pp = s.mallocPointer(1);
            ok(FT_Init_FreeType(pp), "FT_Init_FreeType");
            long lib = pp.get(0);
            IntBuffer a = s.mallocInt(1), b = s.mallocInt(1), c = s.mallocInt(1);
            FT_Library_Version(lib, a, b, c);
            say("freetype version " + a.get(0) + "." + b.get(0) + "." + c.get(0));

            ok(FT_New_Face(lib, ttf, 0, pp), "FT_New_Face");
            FT_Face face = FT_Face.create(pp.get(0));
            say("freetype face " + face.family_nameString() + " " + face.num_glyphs());

            // Characters to glyphs through FreeType's cache, the face
            // opened again by the cache's own request back into Java
            ByteBuffer path = memUTF8(ttf);
            AtomicInteger requests = new AtomicInteger();
            FTC_Face_Requester req = FTC_Face_Requester.create(
                (faceId, library, data, aface) -> {
                    requests.incrementAndGet();
                    return nFT_New_Face(library, memAddress(path), 0, aface);
                });
            ok(FTC_Manager_New(lib, 1, 1, 0, req, null, pp), "FTC_Manager_New");
            long manager = pp.get(0);
            ok(FTC_CMapCache_New(manager, pp), "FTC_CMapCache_New");
            long cmaps = pp.get(0);
            StringBuilder sb = new StringBuilder();
            String chars = "Minecraft \u00e9\u017c\u0142\u20ac\u4e00";
            boolean same = true;
            for (int i = 0; i < chars.length(); i++) {
                int ch = chars.charAt(i);
                int gid = FTC_CMapCache_Lookup(cmaps, 1, -1, ch);
                same &= gid == FT_Get_Char_Index(face, ch);
                sb.append(String.format(" %04x:%d", ch, gid));
            }
            say("freetype cmap" + sb + " requests " + requests.get() +
                " same " + same);
            FTC_Manager_Done(manager);
            req.free();
            memFree(path);

            // Outlines as the font has them: font units, no hinting
            FT_GlyphSlot slot = face.glyph();
            for (int i = 0; i < OUTLINED.length(); i++) {
                char ch = OUTLINED.charAt(i);
                ok(FT_Load_Char(face, ch, FT_LOAD_NO_SCALE), "FT_Load_Char");
                FT_Outline o = slot.outline();
                StringBuilder ends = new StringBuilder(), pts = new StringBuilder();
                for (int k = 0; k < o.n_contours(); k++)
                    ends.append(k == 0 ? "" : ",").append(o.contours().get(k));
                FT_Vector.Buffer p = o.points();
                ByteBuffer tags = o.tags();
                for (int k = 0; k < o.n_points(); k++)
                    pts.append(k == 0 ? "" : ";").append(p.get(k).x()).append(",")
                       .append(p.get(k).y()).append(",").append(tags.get(k) & 1);
                say("freetype outline " + ch + " advance " +
                    slot.metrics().horiAdvance() + " ends " + ends + " points " + pts);
            }

            // Drawn as Minecraft draws its text: a pixel size, no hinting
            ok(FT_Set_Pixel_Sizes(face, 0, PIXELS), "FT_Set_Pixel_Sizes");
            for (int i = 0; i < DRAWN.length(); i++) {
                char ch = DRAWN.charAt(i);
                ok(FT_Load_Char(face, ch, FT_LOAD_RENDER | FT_LOAD_NO_HINTING), "render");
                FT_Bitmap bm = slot.bitmap();
                int w = bm.width(), h = bm.rows(), pitch = bm.pitch();
                say("freetype bitmap " + ch + " " + w + " " + h + " " +
                    slot.bitmap_left() + " " + slot.bitmap_top() + " " +
                    hex(bm.buffer(pitch * h), w, h, pitch));
            }
            FT_Done_Face(face);

            // A bitmap font, BDF
            ok(FT_New_Face(lib, bdf, 0, pp), "FT_New_Face (BDF)");
            FT_Face bf = FT_Face.create(pp.get(0));
            PointerBuffer enc = s.mallocPointer(1), reg = s.mallocPointer(1);
            ok(FT_Get_BDF_Charset_ID(bf, enc, reg), "FT_Get_BDF_Charset_ID");
            ok(FT_Select_Size(bf, 0), "FT_Select_Size");
            ok(FT_Load_Char(bf, 'A', FT_LOAD_DEFAULT), "BDF glyph");
            FT_Bitmap bm = bf.glyph().bitmap();
            StringBuilder bits = new StringBuilder();
            for (int y = 0; y < bm.rows(); y++)
                bits.append(String.format("%02x",
                    bm.buffer(bm.pitch() * bm.rows()).get(y * bm.pitch()) & 0xff));
            say("freetype bdf " + bf.family_nameString() + " " +
                memUTF8(reg.get(0)) + "-" + memUTF8(enc.get(0)) + " " +
                bm.width() + "x" + bm.rows() + " " + bits);
            FT_Done_Face(bf);
            FT_Done_FreeType(lib);
        }
    }

    static long ctlLong(String name, int size) {
        try (MemoryStack s = MemoryStack.stackPush()) {
            ByteBuffer old = s.calloc(8);
            PointerBuffer len = s.pointers(size);
            int err = JEmalloc.je_mallctl(name, old, len, null);
            if (err != 0)
                throw new IllegalStateException("mallctl " + name + ": " + err);
            return size == 4 ? old.getInt(0) & 0xffffffffL : old.getLong(0);
        }
    }

    // jemalloc's statistics are a snapshot, taken again at each epoch
    static long allocated() {
        try (MemoryStack s = MemoryStack.stackPush()) {
            ByteBuffer one = s.calloc(8).putLong(0, 1);
            ByteBuffer old = s.calloc(8);
            if (JEmalloc.je_mallctl("epoch", old, s.pointers(8), one) != 0)
                throw new IllegalStateException("mallctl epoch");
        }
        return ctlLong("stats.allocated", 8);
    }

    static void jemalloc() throws Exception {
        say("jemalloc allocator " + MemoryUtil.getAllocator(false).getClass().getName());
        say("jemalloc functions " + bound(JEmalloc.Functions.class));
        try (MemoryStack s = MemoryStack.stackPush()) {
            ByteBuffer old = s.calloc(8);
            if (JEmalloc.je_mallctl("version", old, s.pointers(8), null) != 0)
                throw new IllegalStateException("mallctl version");
            say("jemalloc version " + memUTF8(old.getLong(0)));
        }
        // The arenas threads are spread over (opt.narenas), and all of
        // them (arenas.narenas): with the one for blocks over
        // opt.oversize_threshold
        say("jemalloc arenas " + ctlLong("arenas.narenas", 4) + " auto " +
            ctlLong("opt.narenas", 4) + " oversize " +
            ctlLong("opt.oversize_threshold", 8) + " cpus " +
            Runtime.getRuntime().availableProcessors());

        // Sizes go up to jemalloc's own classes, not musl's
        long p = JEmalloc.nje_malloc(100);
        long small = JEmalloc.nje_malloc_usable_size(p);
        p = JEmalloc.nje_realloc(p, 5000);
        say("jemalloc usable 100 " + small + " 5000 " +
            JEmalloc.nje_malloc_usable_size(p));
        JEmalloc.nje_free(p);

        long al = JEmalloc.nje_aligned_alloc(65536, 100000);
        say("jemalloc aligned 65536 " + (al != 0 && al % 65536 == 0));
        JEmalloc.nje_free_aligned_sized(al, 65536, 100000);

        long before = allocated();
        long big = JEmalloc.nje_malloc(64L << 20);
        memSet(big, 0x5a, 64L << 20);
        long during = allocated();
        JEmalloc.nje_free_sized(big, 64L << 20);
        long after = allocated();
        say("jemalloc stats grew " + ((during - before) >> 20) + " MiB, fell " +
            ((during - after) >> 20) + " MiB");

        // Four threads allocating, writing and freeing at once, each
        // block checked before it goes back
        final int threads = 4, rounds = 20000;
        AtomicLong wrong = new AtomicLong(), done = new AtomicLong();
        List<Thread> ts = new ArrayList<>();
        for (int t = 0; t < threads; t++) {
            final int id = t;
            Thread th = new Thread(() -> {
                Random r = new Random(id);
                long[] held = new long[64];
                int[] size = new int[64];
                for (int i = 0; i < rounds; i++) {
                    int k = r.nextInt(held.length);
                    if (held[k] != 0) {
                        byte want = (byte) (id * 64 + k);
                        ByteBuffer bb = memByteBuffer(held[k], size[k]);
                        for (int j = 0; j < size[k]; j += 61)
                            if (bb.get(j) != want) { wrong.incrementAndGet(); break; }
                        MemoryUtil.nmemFree(held[k]);
                    }
                    size[k] = 1 + r.nextInt(r.nextBoolean() ? 256 : 65536);
                    held[k] = MemoryUtil.nmemAlloc(size[k]);
                    memSet(held[k], id * 64 + k, size[k]);
                    done.incrementAndGet();
                }
                for (long h : held)
                    MemoryUtil.nmemFree(h);
            });
            ts.add(th);
            th.start();
        }
        for (Thread th : ts)
            th.join();
        say("jemalloc threads " + threads + " allocations " + done.get() +
            " wrong " + wrong.get());
    }

    public interface CLib extends Library {
        int getpid();
        int snprintf(byte[] buf, long size, String format, Object... args);
        void qsort(Pointer base, long count, long size, Compare cmp);
        int uname(UtsName name);
        int open(String path, int flags) throws LastErrorException;
        long strlen(Pointer s);

        interface Compare extends Callback {
            int invoke(Pointer a, Pointer b);
        }
    }

    @Structure.FieldOrder({"sysname", "nodename", "release", "version", "machine", "domainname"})
    public static class UtsName extends Structure {
        public byte[] sysname = new byte[65], nodename = new byte[65],
            release = new byte[65], version = new byte[65],
            machine = new byte[65], domainname = new byte[65];

        static String str(byte[] b) {
            int n = 0;
            while (n < b.length && b[n] != 0)
                n++;
            return new String(b, 0, n);
        }
    }

    static void jna() {
        String natives = System.getProperty("java.library.path");
        say("jna version " + Native.VERSION + " native " + Native.VERSION_NATIVE +
            " pointer " + Native.POINTER_SIZE);
        String[] left = new File(natives).list();
        say("jna loaded from " + System.getProperty("jnidispatch.path", "java itself") +
            ", unpacked " + (left == null ? -1 : left.length));

        CLib c = Native.load("c", CLib.class);
        say("jna getpid " + c.getpid() + " " + ProcessHandle.current().pid());

        byte[] buf = new byte[64];
        int n = c.snprintf(buf, buf.length, "%d %s %.2f %ld", 42, "abc", 3.14159, -7L);
        say("jna snprintf " + n + " " + new String(buf, 0, Math.max(n, 0)));

        int count = 1000;
        Memory arr = new Memory(4L * count);
        Random r = new Random(26);
        int[] want = new int[count];
        for (int i = 0; i < count; i++) {
            want[i] = r.nextInt(1000000) - 500000;
            arr.setInt(4L * i, want[i]);
        }
        Arrays.sort(want);
        AtomicInteger calls = new AtomicInteger();
        CLib.Compare cmp = (x, y) -> {
            calls.incrementAndGet();
            return Integer.compare(x.getInt(0), y.getInt(0));
        };
        c.qsort(arr, count, 4, cmp);
        boolean sorted = true;
        for (int i = 0; i < count; i++)
            sorted &= arr.getInt(4L * i) == want[i];
        say("jna qsort " + count + " sorted " + sorted + " calls " +
            (calls.get() > count ? "more than " + count : calls.get()));

        UtsName u = new UtsName();
        int rc = c.uname(u);
        say("jna uname " + rc + " " + UtsName.str(u.sysname) + " " +
            UtsName.str(u.release) + " " + UtsName.str(u.machine));

        try {
            c.open("/w/not-there", 0);
            say("jna errno none");
        } catch (LastErrorException e) {
            say("jna errno " + e.getErrorCode());
        }

        Memory m = new Memory(16);
        m.setString(0, "ThreadOS");
        say("jna strlen " + c.strlen(m));
    }

    public static void main(String[] args) throws Exception {
        String part = args.length > 2 ? args[2] : "all";
        if (part.equals("all") || part.equals("freetype"))
            freetype(args[0], args[1]);
        if (part.equals("all") || part.equals("jemalloc"))
            jemalloc();
        if (part.equals("all") || part.equals("jna"))
            jna();
        say("done");
    }
}

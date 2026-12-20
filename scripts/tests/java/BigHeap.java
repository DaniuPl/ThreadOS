/* BigHeap: a heap the size a game asks for (scripts/tests/t_bigheap.py).
 *
 * Minecraft's launcher starts java with -Xmx2G and more; the machine
 * must then hold that much of the heap at once, most of it in frames
 * above 4 GiB on a PC (the gap below 4 GiB is the devices'). This
 * fills 'mib' MiB of the heap with arrays that stay reachable, each
 * with words of its own, and reads every one back; then again after a
 * full collection has moved them, and after an eighth of them was
 * replaced while the rest stayed, so that young collections run with
 * the old generation full.
 *
 * Lines starting with '~' are for the log only.
 */

import java.lang.management.ManagementFactory;

public class BigHeap {
    static final int LONGS = 16384;              /* 128 KiB: below G1's humongous size */
    static final int STEP = 64;                  /* a word every 512 bytes */

    static long word(long array, int k) {
        return array * 0x9E3779B97F4A7C15L + k * 0x632BE59BD9B4E019L + 1;
    }

    static void fill(long[] x, long name) {
        for (int k = 0; k < LONGS; k += STEP)
            x[k] = word(name, k);
    }

    static boolean holds(long[] x, long name) {
        for (int k = 0; k < LONGS; k += STEP)
            if (x[k] != word(name, k))
                return false;
        return true;
    }

    /* How many arrays hold what they were given */
    static int intact(long[][] keep, long[] names) {
        int good = 0;
        for (int i = 0; i < keep.length; i++)
            good += holds(keep[i], names[i]) ? 1 : 0;
        return good;
    }

    static long mib(long bytes) {
        return bytes >> 20;
    }

    public static void main(String[] args) {
        int mib = Integer.parseInt(args[0]);
        Runtime rt = Runtime.getRuntime();
        var os = (com.sun.management.OperatingSystemMXBean)
                ManagementFactory.getOperatingSystemMXBean();
        System.out.println("~the machine has " + mib(os.getTotalMemorySize())
                           + " MiB, the heap may grow to "
                           + mib(rt.maxMemory()) + " MiB");
        System.out.println("the heap may grow to at least " + mib
                           + " MiB: " + (mib(rt.maxMemory()) >= mib ? "yes" : "no"));

        int n = mib * 8;
        long[][] keep = new long[n][];
        long[] names = new long[n];
        long t0 = System.currentTimeMillis();
        for (int i = 0; i < n; i++) {
            keep[i] = new long[LONGS];
            names[i] = i;
            fill(keep[i], i);
        }
        long used = mib(rt.totalMemory() - rt.freeMemory());
        System.out.println("~" + used + " MiB of the heap in use, filled in "
                           + (System.currentTimeMillis() - t0) + " ms");
        System.out.println(mib + " MiB in " + n + " arrays, all reachable at once: "
                           + (used >= mib ? "yes" : "no"));
        System.out.println("every array holds what it was given: "
                           + (intact(keep, names) == n ? "yes" : "no"));

        System.gc();
        System.out.println("and still does after a full collection: "
                           + (intact(keep, names) == n ? "yes" : "no"));

        /* an eighth of them anew, twice over: young collections, the old
           generation full of the rest */
        long name = n;
        for (int round = 0; round < 2; round++)
            for (int i = round; i < n; i += 8) {
                keep[i] = new long[LONGS];
                names[i] = name;
                fill(keep[i], name++);
            }
        System.out.println("and after a quarter of them was made anew: "
                           + (intact(keep, names) == n ? "yes" : "no"));
        System.out.println("~done in " + (System.currentTimeMillis() - t0) + " ms");
    }
}

// What t_java runs with OpenJDK on ThreadOS and on this machine's Linux:
// every line it prints is compared, so everything here is deterministic -
// no times, no addresses, no hash orders, nothing of the machine's own.
//
//   java JProg.java <host> <echo port> <dir>
//
// <host>:<port> is a TCP server that sends a line back as it came; <dir>
// is where it writes jprog.out, which the test reads off the disk.

import java.io.*;
import java.lang.invoke.*;
import java.lang.management.*;
import java.math.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.*;
import java.text.Normalizer;
import java.time.*;
import java.time.format.DateTimeFormatter;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import java.util.regex.*;
import java.util.stream.*;
import java.util.zip.*;
import javax.crypto.*;
import javax.crypto.spec.*;

public class JProg {
    sealed interface Shape permits Circle, Square, Rect {}
    record Circle(double r) implements Shape {}
    record Square(double side) implements Shape {}
    record Rect(double w, double h) implements Shape {}

    static double area(Shape s) {
        return switch (s) {
            case Circle c -> Math.PI * c.r() * c.r();
            case Square q -> q.side() * q.side();
            case Rect(double w, double h) when w == h -> -1;
            case Rect(double w, double h) -> w * h;
        };
    }

    static int depth;

    static void recurse() {
        depth++;
        recurse();
    }

    static String hex(byte[] b) {
        return HexFormat.of().formatHex(b);
    }

    static final StringBuilder file = new StringBuilder();

    static void say(String s) {
        System.out.println(s);
        file.append(s).append('\n');
    }

    // Work for the JIT: run often enough that both compilers take it
    static long collatz(long n) {
        long steps = 0;
        while (n != 1) {
            n = (n & 1) == 0 ? n >> 1 : 3 * n + 1;
            steps++;
        }
        return steps;
    }

    static int sieve(int n) {
        boolean[] composite = new boolean[n + 1];
        int count = 0;
        for (int i = 2; i <= n; i++) {
            if (composite[i])
                continue;
            count++;
            for (long j = (long) i * i; j <= n; j += i)
                composite[(int) j] = true;
        }
        return count;
    }

    public static void main(String[] args) throws Throwable {
        String host = args[0];
        int port = Integer.parseInt(args[1]);
        Path dir = Path.of(args[2]);

        // Numbers
        BigInteger f = BigInteger.ONE;
        for (int i = 2; i <= 50; i++)
            f = f.multiply(BigInteger.valueOf(i));
        say("50! = " + f);
        say("2^521-1 is prime: " + BigInteger.TWO.pow(521).subtract(BigInteger.ONE).isProbablePrime(50));
        say("7^222 mod 1000003 = " + BigInteger.valueOf(7).modPow(BigInteger.valueOf(222), BigInteger.valueOf(1000003)));
        say("1/7 to 40 digits = " + BigDecimal.ONE.divide(BigDecimal.valueOf(7), new MathContext(40)));
        say("long overflow: " + (Long.MAX_VALUE + 1) + ", " + Math.floorMod(-7, 3) + ", " + Integer.toBinaryString(-8 >>> 28));
        say("doubles: " + (0.1 + 0.2) + " " + Math.sqrt(2) + " " + StrictMath.sin(1) + " " + StrictMath.exp(10) + " " + Math.pow(2, 0.5));
        say(String.format(Locale.ROOT, "formatted: %.10f %e %08x %,d", Math.E, 6.02214076e23, 48879, 1234567890));
        say("float: " + (float) (1.0 / 3) + " " + Float.intBitsToFloat(0x7f7fffff) + " " + Double.MIN_VALUE);

        // Text
        String s = "ThreadOS \u03c0 \u00e9t\u00e9 \u4e2d\u6587 \ud83d\ude00";
        say("length " + s.length() + ", code points " + s.codePointCount(0, s.length())
                + ", UTF-8 bytes " + s.getBytes(StandardCharsets.UTF_8).length);
        say("upper: " + hex(s.toUpperCase(Locale.ROOT).getBytes(StandardCharsets.UTF_8)));
        say("NFD: " + Normalizer.normalize("\u00e9", Normalizer.Form.NFD).length()
                + ", NFC back: " + Normalizer.normalize("e\u0301", Normalizer.Form.NFC).equals("\u00e9"));
        Matcher m = Pattern.compile("(\\w+)@(\\w+)\\.(com|org)").matcher("a@b.com, x@yz.org, bad@x.net");
        List<String> found = new ArrayList<>();
        while (m.find())
            found.add(m.group(2) + "/" + m.group(3));
        say("regex: " + found);
        String block = """
                one
                  two
                three""";
        say("text block: " + block.lines().map(String::strip).collect(Collectors.joining("|")));

        // Collections, streams, records, patterns
        Map<Integer, List<String>> byLen = Stream.of("pear", "fig", "apple", "kiwi", "plum", "date", "banana")
                .collect(Collectors.groupingBy(String::length, TreeMap::new, Collectors.toList()));
        say("grouped: " + byLen);
        say("sum of squares below 10^6, in parallel: " + LongStream.range(0, 1_000_000).parallel().map(x -> x * x).sum());
        List<Shape> shapes = List.of(new Circle(1), new Square(2), new Rect(2, 3), new Rect(4, 4));
        say("areas: " + shapes.stream().map(x -> String.format(Locale.ROOT, "%.4f", area(x))).toList());
        say("record: " + new Rect(1.5, 2) + " equal " + new Rect(1.5, 2).equals(new Rect(1.5, 2)));
        Object o = 42;
        if (o instanceof Integer i && i > 40)
            say("pattern: an Integer over 40, " + (i + 1));

        // Reflection, method handles, lambdas
        MethodHandle mh = MethodHandles.lookup().findStatic(JProg.class, "collatz",
                MethodType.methodType(long.class, long.class));
        say("method handle: collatz(27) = " + (long) mh.invokeExact(27L));
        say("reflection: " + Arrays.stream(Rect.class.getRecordComponents()).map(c -> c.getName()).toList()
                + " " + Shape.class.isSealed());

        // The JIT: hot loops, compiled
        long best = 0, arg = 0;
        for (long n = 1; n < 300_000; n++) {
            long c = collatz(n);
            if (c > best) {
                best = c;
                arg = n;
            }
        }
        say("longest Collatz chain below 300000: " + arg + " (" + best + " steps)");
        int primes = 0;
        for (int round = 0; round < 20; round++)
            primes = sieve(2_000_000);
        say("primes below 2000000: " + primes);
        CompilationMXBean jit = ManagementFactory.getCompilationMXBean();
        say("a JIT compiler: " + (jit != null && jit.getName().contains("HotSpot")));

        // Exceptions, among them the ones the VM finds through a fault
        try {
            int zero = args.length - 3;
            say("not reached " + (1 / zero));
        } catch (ArithmeticException e) {
            say("caught: " + e);
        }
        try {
            String none = args.length > 99 ? "x" : null;
            say("not reached " + none.length());
        } catch (NullPointerException e) {
            say("caught a NullPointerException");
        }
        try {
            int[] a = new int[3];
            a[args.length] = 1;
        } catch (ArrayIndexOutOfBoundsException e) {
            say("caught: " + e.getMessage());
        }
        try {
            recurse();
        } catch (StackOverflowError e) {
            say("stack overflow caught, deeper than 1000 calls: " + (depth > 1000));
        }
        // Again, the guard pages put back after the first time
        depth = 0;
        try {
            recurse();
        } catch (StackOverflowError e) {
            say("and caught again: " + (depth > 1000));
        }

        // Threads
        AtomicLong atomic = new AtomicLong();
        long[] plain = new long[1];
        Object lock = new Object();
        Thread[] ts = new Thread[8];
        for (int t = 0; t < ts.length; t++) {
            ts[t] = new Thread(() -> {
                for (int i = 0; i < 100_000; i++) {
                    atomic.incrementAndGet();
                    synchronized (lock) {
                        plain[0]++;
                    }
                }
            });
            ts[t].start();
        }
        for (Thread t : ts)
            t.join();
        say("8 threads, 100000 each: atomic " + atomic.get() + ", under a lock " + plain[0]);
        try (ExecutorService pool = Executors.newFixedThreadPool(4)) {
            List<Future<Integer>> fs = new ArrayList<>();
            for (int i = 1; i <= 16; i++) {
                int k = i;
                fs.add(pool.submit(() -> sieve(10_000 * k)));
            }
            long total = 0;
            for (Future<Integer> x : fs)
                total += x.get();
            say("a pool of 4 threads, 16 tasks: " + total);
        }
        try (ExecutorService virt = Executors.newVirtualThreadPerTaskExecutor()) {
            List<Future<Integer>> fs = new ArrayList<>();
            for (int i = 0; i < 1000; i++) {
                int k = i;
                fs.add(virt.submit(() -> {
                    Thread.sleep(1);
                    return k;
                }));
            }
            long total = 0;
            for (Future<Integer> x : fs)
                total += x.get();
            say("1000 virtual threads: " + total);
        }
        CompletableFuture<String> cf = CompletableFuture.supplyAsync(() -> 6)
                .thenApply(x -> x * 7).thenCombine(CompletableFuture.supplyAsync(() -> "!"), (a, b) -> a + b);
        say("completable future: " + cf.get());
        ConcurrentHashMap<Integer, Integer> chm = new ConcurrentHashMap<>();
        IntStream.range(0, 100_000).parallel().forEach(i -> chm.merge(i % 100, 1, Integer::sum));
        say("concurrent map: " + chm.size() + " keys, each " + new TreeSet<>(chm.values()));

        // The garbage collector
        List<byte[]> keep = new ArrayList<>();
        long made = 0;
        for (int i = 0; i < 400; i++) {
            byte[] b = new byte[1 << 20];
            b[i] = (byte) i;
            made += b.length;
            if (i % 50 == 0)
                keep.add(b);
        }
        System.gc();
        long collections = 0;
        for (GarbageCollectorMXBean gc : ManagementFactory.getGarbageCollectorMXBeans())
            collections += Math.max(0, gc.getCollectionCount());
        int kept = 0;
        for (int i = 0; i < keep.size(); i++)
            kept += keep.get(i)[i * 50] == (byte) (i * 50) ? 1 : 0;
        say("made " + (made >> 20) + " MiB, kept " + kept + " of them intact, the collector ran: " + (collections > 0));

        // Hashes, ciphers, compression
        byte[] data = "The quick brown fox jumps over the lazy dog".getBytes(StandardCharsets.US_ASCII);
        say("SHA-256: " + hex(MessageDigest.getInstance("SHA-256").digest(data)));
        say("SHA3-256: " + hex(MessageDigest.getInstance("SHA3-256").digest(data)));
        say("MD5: " + hex(MessageDigest.getInstance("MD5").digest(data)));
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec("key".getBytes(StandardCharsets.US_ASCII), "HmacSHA256"));
        say("HMAC-SHA256: " + hex(mac.doFinal(data)));
        Cipher aes = Cipher.getInstance("AES/GCM/NoPadding");
        byte[] key = new byte[16], iv = new byte[12];
        for (int i = 0; i < 16; i++)
            key[i] = (byte) (i * 17);
        aes.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, iv));
        byte[] sealed = aes.doFinal(data);
        say("AES-GCM: " + hex(sealed));
        aes.init(Cipher.DECRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, iv));
        say("and back: " + new String(aes.doFinal(sealed), StandardCharsets.US_ASCII));
        KeyPairGenerator kpg = KeyPairGenerator.getInstance("Ed25519");
        KeyPair kp = kpg.generateKeyPair();
        Signature sig = Signature.getInstance("Ed25519");
        sig.initSign(kp.getPrivate());
        sig.update(data);
        byte[] signature = sig.sign();
        sig.initVerify(kp.getPublic());
        sig.update(data);
        say("Ed25519: a signature of " + signature.length + " bytes, verified: " + sig.verify(signature));
        CRC32 crc = new CRC32();
        crc.update(data);
        say("CRC32: " + Long.toHexString(crc.getValue()));
        byte[] big = new byte[100_000];
        for (int i = 0; i < big.length; i++)
            big[i] = (byte) ("abcdefgh".charAt(i % 8) + (i / 1000) % 3);
        ByteArrayOutputStream gz = new ByteArrayOutputStream();
        try (GZIPOutputStream out = new GZIPOutputStream(gz)) {
            out.write(big);
        }
        byte[] back;
        try (GZIPInputStream in = new GZIPInputStream(new ByteArrayInputStream(gz.toByteArray()))) {
            back = in.readAllBytes();
        }
        say("gzip: " + big.length + " bytes, back the same: " + Arrays.equals(big, back)
                + ", smaller than a tenth: " + (gz.size() < big.length / 10));

        // Dates, with the zone rules the JDK carries
        LocalDate d = LocalDate.of(2026, 12, 18);
        say("date: " + d.plusDays(100) + " " + d.getDayOfWeek() + " " + d.isLeapYear() + " week "
                + d.get(java.time.temporal.IsoFields.WEEK_OF_WEEK_BASED_YEAR));
        ZonedDateTime z = Instant.parse("2020-06-01T12:00:00Z").atZone(ZoneId.of("Europe/Warsaw"));
        say("zoned: " + z.format(DateTimeFormatter.ISO_OFFSET_DATE_TIME) + ", in New York "
                + z.withZoneSameInstant(ZoneId.of("America/New_York")).toLocalTime());
        say("duration: " + Duration.ofSeconds(100_000).plusMillis(250));

        // Files
        Path sub = Files.createDirectories(dir.resolve("jprog.d"));
        for (int i = 0; i < 5; i++)
            Files.writeString(sub.resolve("f" + i + ".txt"), "file " + i + "\n".repeat(i + 1));
        try (Stream<Path> list = Files.list(sub)) {
            say("files: " + list.map(p -> p.getFileName() + ":" + p.toFile().length()).sorted().toList());
        }
        byte[] blob = new byte[300_000];
        new Random(7).nextBytes(blob);
        Files.write(sub.resolve("blob"), blob);
        try (RandomAccessFile raf = new RandomAccessFile(sub.resolve("blob").toFile(), "r")) {
            raf.seek(123_457);
            byte[] part = new byte[50_000];
            raf.readFully(part);
            say("a file of 300000 bytes, read back from the middle: "
                    + Arrays.equals(part, Arrays.copyOfRange(blob, 123_457, 173_457)));
        }
        try (Stream<Path> walk = Files.walk(sub)) {
            walk.sorted(Comparator.reverseOrder()).forEach(p -> p.toFile().delete());
        }
        say("and gone: " + !Files.exists(sub));

        // The network
        try (Socket sock = new Socket(host, port);
             BufferedReader in = new BufferedReader(new InputStreamReader(sock.getInputStream(), StandardCharsets.UTF_8));
             Writer out = new OutputStreamWriter(sock.getOutputStream(), StandardCharsets.UTF_8)) {
            out.write("echo from java\n");
            out.flush();
            say("TCP: " + in.readLine());
        }

        say("the end");
        Files.writeString(dir.resolve("jprog.out"), file.toString());
    }
}

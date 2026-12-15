// t_java: what Java on ThreadOS is asked to do, printed a line at a
// time. The same class run by the same release of OpenJDK on Linux
// prints the same lines: nothing here depends on the machine, the
// time or the order threads happen to run in.
//
// java JProg HOST PORT CLOSED DIR - an echo server at HOST:PORT, nothing
// listening at HOST:CLOSED, files in DIR

import java.io.*;
import java.lang.reflect.Modifier;
import java.math.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.*;
import java.time.*;
import java.time.format.DateTimeFormatter;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import java.util.function.*;
import java.util.regex.*;
import java.util.stream.*;
import java.util.zip.*;
import javax.crypto.Cipher;
import javax.crypto.Mac;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

public class JProg {
    sealed interface Shape permits Circle, Rect {}
    record Circle(double r) implements Shape {}
    record Rect(double w, double h) implements Shape {}

    // UTF-8 whatever the console's encoding is said to be
    static final PrintStream OUT = new PrintStream(
        new FileOutputStream(FileDescriptor.out), true, StandardCharsets.UTF_8);

    static void say(String s) {
        OUT.println(s);
    }

    static String hex(byte[] b) {
        return HexFormat.of().formatHex(b);
    }

    static double area(Shape s) {
        return switch (s) {
            case Circle c -> StrictMath.PI * c.r() * c.r();
            case Rect(double w, double h) -> w * h;
        };
    }

    // Hot enough for both JIT compilers: the interpreter, then C1, then
    // C2 run it, and each must come to the same sum
    static long mix(int n) {
        long h = 1125899906842597L;
        for (int i = 0; i < n; i++)
            h = 31 * h + (i ^ (h >>> 17));
        return h;
    }

    // Called with null only once compiled: the null check is then the
    // processor's fault, which the VM turns into the exception
    static int len(String s) {
        return s.length();
    }

    static int div(int a, int b) {
        return a / b;
    }

    static int depth;

    static void down() {
        depth++;
        down();
    }

    static void numbers() {
        say("long overflow " + (Long.MAX_VALUE + 1));
        say("int division " + (-7 / 2) + " " + (-7 % 2) + " " + Math.floorMod(-7, 2));
        say("double " + (0.1 + 0.2) + " " + (1.0 / 3) + " " + Double.MIN_VALUE);
        say("float " + (float) (1.0 / 3) + " " + Float.intBitsToFloat(0x7f7fffff));
        say("strict " + StrictMath.sin(1.0) + " " + StrictMath.exp(10.5) + " "
            + StrictMath.log(7.0) + " " + StrictMath.pow(2.5, 7.25) + " "
            + StrictMath.atan2(3, -4) + " " + StrictMath.cbrt(1000.001));
        say("sqrt " + Math.sqrt(2) + " fma " + Math.fma(0.1, 10.0, -1.0));
        BigInteger f = BigInteger.ONE;
        for (int i = 2; i <= 100; i++)
            f = f.multiply(BigInteger.valueOf(i));
        say("100! " + f);
        say("2^521-1 prime " + BigInteger.TWO.pow(521).subtract(BigInteger.ONE)
            .isProbablePrime(50));
        say("modpow " + BigInteger.valueOf(7).modPow(BigInteger.valueOf(123456789),
            new BigInteger("1000000000000000000000007")));
        say("decimal " + BigDecimal.ONE.divide(BigDecimal.valueOf(7),
            new MathContext(60)));
        say("decimal sum " + new BigDecimal("0.1").add(new BigDecimal("0.2")));
        say("hex " + Long.toHexString(Double.doubleToLongBits(Math.E)) + " "
            + Integer.toBinaryString(-42 >>> 20) + " " + Long.bitCount(0xF0F0F0F0F0L));
    }

    static void text() {
        String s = "zażółć gęślą jaźń";
        byte[] u = s.getBytes(StandardCharsets.UTF_8);
        say("utf-8 " + u.length + " bytes " + hex(Arrays.copyOf(u, 8)) + " back "
            + new String(u, StandardCharsets.UTF_8).equals(s));
        say("upper " + s.toUpperCase(Locale.ROOT) + " hash " + s.hashCode());
        say("format " + String.format(Locale.ROOT, "%08.3f|%-6s|%x|%,d|%e",
            Math.PI, "ab", 48879, 1234567890, 6.02214076e23));
        Matcher m = Pattern.compile("(\\w+)@(\\w+)\\.org").matcher(
            "write to alice@example.org or bob@test.org");
        List<String> found = new ArrayList<>();
        while (m.find())
            found.add(m.group(2) + ":" + m.group(1));
        say("regex " + found);
        String block = """
            one
              two
            three""";
        say("text block " + block.lines().map(String::strip)
            .collect(Collectors.joining(",")));
        say("split " + Arrays.toString("a,,b,c,,".split(",")) + " repeat "
            + "ab".repeat(3) + " chars " + "ThreadOS".chars().sum());
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 10; i++)
            sb.append(i).append(i % 3 == 0 ? "|" : "");
        say("builder " + sb.reverse());
    }

    static void collections() {
        Map<String, Integer> hm = new HashMap<>();
        for (String w : "the quick brown fox jumps over the lazy dog the end".split(" "))
            hm.merge(w, 1, Integer::sum);
        say("hash map " + hm);
        TreeMap<Integer, List<String>> byLen = hm.keySet().stream()
            .collect(Collectors.groupingBy(String::length, TreeMap::new,
                Collectors.collectingAndThen(Collectors.toList(),
                    l -> { Collections.sort(l); return l; })));
        say("grouped " + byLen);
        List<Integer> nums = IntStream.rangeClosed(1, 30).boxed()
            .collect(Collectors.toCollection(ArrayList::new));
        Collections.shuffle(nums, new Random(42));
        say("shuffled " + nums);
        nums.sort(Comparator.comparing((Integer x) -> x % 5).thenComparing(x -> -x));
        say("sorted " + nums);
        Random r = new Random(2024);
        say("random " + r.nextInt(1000) + " " + r.nextLong() + " " + r.nextDouble()
            + " " + r.nextGaussian());
        PriorityQueue<String> pq = new PriorityQueue<>(Comparator.reverseOrder());
        pq.addAll(List.of("pear", "apple", "fig", "kiwi"));
        StringBuilder out = new StringBuilder();
        while (!pq.isEmpty())
            out.append(pq.poll()).append(' ');
        say("queue " + out.toString().trim());
        Deque<Integer> dq = new ArrayDeque<>();
        for (int i = 0; i < 5; i++) {
            dq.addFirst(i);
            dq.addLast(-i);
        }
        say("deque " + dq);
        BitSet bits = new BitSet();
        for (int i = 2; i < 100; i++)
            bits.set(i);
        for (int i = 2; i * i < 100; i++)
            if (bits.get(i))
                for (int j = i * i; j < 100; j += i)
                    bits.clear(j);
        say("primes " + bits.cardinality() + " " + bits);
        say("stream " + Stream.iterate(1L, x -> x * 3).limit(15)
            .filter(x -> x % 2 == 1).mapToLong(Long::longValue).summaryStatistics());
    }

    static void language() throws Throwable {
        List<Shape> shapes = List.of(new Circle(1.5), new Rect(2, 3.25), new Circle(0.5));
        say("records " + shapes + " area " + shapes.stream().mapToDouble(JProg::area).sum());
        Object[] things = { 42, "forty-two", 4.2, List.of(4, 2), null };
        StringBuilder sb = new StringBuilder();
        for (Object o : things) {
            sb.append(switch (o) {
                case null -> "null";
                case Integer i when i > 40 -> "big int " + i;
                case Integer i -> "int " + i;
                case String s -> "string of " + s.length();
                case List<?> l -> "list of " + l.size();
                default -> "other " + o.getClass().getSimpleName();
            }).append("; ");
        }
        say("patterns " + sb);
        Function<Integer, Integer> twice = x -> x * 2;
        BiFunction<Integer, Integer, Integer> add = Integer::sum;
        Supplier<String> hi = () -> "hi";
        say("lambdas " + twice.andThen(x -> x + 1).apply(20) + " " + add.apply(2, 3)
            + " " + hi.get());
        var m = JProg.class.getDeclaredMethod("div", int.class, int.class);
        say("reflection " + m.getName() + " " + m.invoke(null, 84, 2) + " "
            + Modifier.toString(m.getModifiers()));
        var mh = java.lang.invoke.MethodHandles.lookup().findStatic(JProg.class,
            "mix", java.lang.invoke.MethodType.methodType(long.class, int.class));
        say("method handle " + (long) mh.invokeExact(10));
        int[][] grid = new int[4][5];
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 5; j++)
                grid[i][j] = i * j;
        say("arrays " + Arrays.deepToString(grid) + " " + Arrays.stream(grid)
            .flatMapToInt(Arrays::stream).sum());
        Optional<String> none = Optional.empty();
        say("optional " + none.map(String::length).orElse(-1) + " "
            + Optional.of("abc").map(String::toUpperCase).get());
        try {
            Object o = "x";
            Integer i = (Integer) o;
            say("no exception " + i);
        } catch (ClassCastException e) {
            say("class cast " + e.getMessage().replaceAll(" \\(.*\\)$", ""));
        }
        try {
            int[] a = new int[3];
            a[3] = 1;
        } catch (ArrayIndexOutOfBoundsException e) {
            say("bounds " + e.getMessage());
        }
    }

    static void jit() {
        long first = mix(1000);
        long sum = 0;
        for (int i = 0; i < 4000; i++)
            sum += mix(5000);
        say("jit mix " + first + " " + sum);
        // The same once compiled: a null, a division by zero
        int total = 0;
        for (int i = 0; i < 200000; i++)
            total += len("abc") + div(i, 7);
        say("warm " + total);
        try {
            say("length " + len(null));
        } catch (NullPointerException e) {
            say("compiled null check: " + e.getClass().getName());
        }
        try {
            say("quotient " + div(1, 0));
        } catch (ArithmeticException e) {
            say("compiled division: " + e.getMessage());
        }
        try {
            down();
        } catch (StackOverflowError e) {
            say("stack overflow caught: " + (depth > 1000));
        }
    }

    static void memory() {
        List<int[]> keep = new ArrayList<>();
        long made = 0;
        for (int i = 0; i < 2000; i++) {
            int[] a = new int[16384];
            a[i % a.length] = i;
            made += a.length;
            if (i % 100 == 0)
                keep.add(a);
        }
        Object o = new Object();
        java.lang.ref.WeakReference<Object> weak = new java.lang.ref.WeakReference<>(o);
        o = null;
        for (int i = 0; i < 5 && weak.get() != null; i++)
            System.gc();
        long kept = keep.stream().mapToLong(a -> Arrays.stream(a).sum()).sum();
        say("garbage " + made * 4 / (1 << 20) + " MiB made, " + keep.size()
            + " arrays kept holding " + kept + ", weak cleared " + (weak.get() == null));
    }

    static void threads() throws Exception {
        ExecutorService pool = Executors.newFixedThreadPool(8);
        List<Future<Long>> parts = new ArrayList<>();
        for (int t = 0; t < 8; t++) {
            final int from = t * 1_000_000;
            parts.add(pool.submit(() -> {
                long s = 0;
                for (int i = from; i < from + 1_000_000; i++)
                    s += (long) i * i % 1000;
                return s;
            }));
        }
        long total = 0;
        for (Future<Long> f : parts)
            total += f.get();
        say("pool " + total);
        AtomicLong atomic = new AtomicLong();
        long[] plain = { 0 };
        Object lock = new Object();
        ConcurrentHashMap<Integer, Integer> chm = new ConcurrentHashMap<>();
        CountDownLatch go = new CountDownLatch(1);
        List<Future<?>> waits = new ArrayList<>();
        for (int t = 0; t < 8; t++) {
            waits.add(pool.submit(() -> {
                go.await();
                for (int i = 0; i < 20000; i++) {
                    atomic.incrementAndGet();
                    synchronized (lock) {
                        plain[0]++;
                    }
                    chm.merge(i % 97, 1, Integer::sum);
                }
                return null;
            }));
        }
        go.countDown();
        for (Future<?> f : waits)
            f.get();
        pool.shutdown();
        say("shared " + atomic.get() + " " + plain[0] + " " + chm.size() + " "
            + chm.values().stream().mapToInt(Integer::intValue).sum() + " terminated "
            + pool.awaitTermination(60, TimeUnit.SECONDS));
        say("parallel " + LongStream.rangeClosed(1, 3_000_000).parallel()
            .map(x -> x * x % 1009).sum());
        CompletableFuture<String> cf = CompletableFuture.supplyAsync(() -> "async")
            .thenApply(s -> s + " then")
            .thenCombine(CompletableFuture.supplyAsync(() -> 21 * 2), (s, n) -> s + " " + n);
        say("completable " + cf.get(60, TimeUnit.SECONDS));
        BlockingQueue<Integer> q = new ArrayBlockingQueue<>(4);
        Thread producer = Thread.ofPlatform().name("producer").start(() -> {
            try {
                for (int i = 1; i <= 100; i++)
                    q.put(i);
                q.put(-1);
            } catch (InterruptedException e) {
                throw new RuntimeException(e);
            }
        });
        long got = 0;
        for (int x; (x = q.take()) != -1; )
            got += x;
        producer.join();
        say("queue between threads " + got + " " + producer.getName());
        try (var exec = Executors.newVirtualThreadPerTaskExecutor()) {
            List<Future<Integer>> vs = new ArrayList<>();
            for (int i = 0; i < 1000; i++) {
                final int k = i;
                vs.add(exec.submit(() -> {
                    Thread.sleep(1);
                    return k;
                }));
            }
            int vsum = 0;
            for (Future<Integer> f : vs)
                vsum += f.get();
            say("virtual threads " + vsum);
        }
    }

    static void files(Path dir) throws IOException {
        Path d = dir.resolve("jprog");
        Files.createDirectories(d.resolve("sub"));
        List<String> lines = new ArrayList<>();
        for (int i = 0; i < 500; i++)
            lines.add("line " + i + " " + "x".repeat(i % 37));
        Path f = d.resolve("lines.txt");
        Files.write(f, lines);
        say("file size " + Files.size(f) + " lines back " + Files.readAllLines(f).equals(lines));
        try (RandomAccessFile raf = new RandomAccessFile(d.resolve("raf.bin").toFile(), "rw")) {
            for (int i = 0; i < 1000; i++)
                raf.writeInt(i * i);
            raf.seek(4 * 500);
            say("random access " + raf.readInt() + " length " + raf.length());
        }
        Files.writeString(d.resolve("sub/b.txt"), "bee");
        Files.writeString(d.resolve("sub/a.txt"), "ay");
        Files.move(d.resolve("sub/b.txt"), d.resolve("sub/c.txt"));
        try (Stream<Path> walk = Files.walk(d)) {
            say("walk " + walk.map(p -> d.relativize(p).toString()).sorted().toList());
        }
        say("read " + Files.readString(d.resolve("sub/c.txt")) + " exists "
            + Files.exists(d.resolve("sub/b.txt")));
        Files.delete(d.resolve("sub/a.txt"));
        try (Stream<Path> list = Files.list(d.resolve("sub"))) {
            say("after delete " + list.map(p -> p.getFileName().toString()).toList());
        }
        try {
            Files.readString(d.resolve("nothing.txt"));
        } catch (NoSuchFileException e) {
            say("missing file: " + e.getClass().getSimpleName());
        }
        try (var out = new PrintWriter(Files.newBufferedWriter(dir.resolve("jprog.out")))) {
            for (int i = 0; i < 100; i++)
                out.println(i + " " + Long.toHexString(mix(i)));
        }
    }

    static void bytes() throws Exception {
        byte[] data = new byte[100000];
        for (int i = 0; i < data.length; i++)
            data[i] = (byte) (i * 7 + i / 300);
        CRC32 crc = new CRC32();
        crc.update(data);
        Adler32 adler = new Adler32();
        adler.update(data);
        say("crc32 " + Long.toHexString(crc.getValue()) + " adler " + Long.toHexString(adler.getValue()));
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        try (GZIPOutputStream gz = new GZIPOutputStream(bo)) {
            gz.write(data);
        }
        byte[] back;
        try (GZIPInputStream gi = new GZIPInputStream(new ByteArrayInputStream(bo.toByteArray()))) {
            back = gi.readAllBytes();
        }
        say("gzip round trip " + Arrays.equals(data, back) + " smaller " + (bo.size() < data.length));
        ByteArrayOutputStream zo = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(zo)) {
            for (String n : List.of("a.txt", "dir/b.txt")) {
                zip.putNextEntry(new ZipEntry(n));
                zip.write(("contents of " + n).getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
        }
        List<String> entries = new ArrayList<>();
        try (ZipInputStream zin = new ZipInputStream(new ByteArrayInputStream(zo.toByteArray()))) {
            for (ZipEntry e; (e = zin.getNextEntry()) != null; )
                entries.add(e.getName() + "=" + new String(zin.readAllBytes(), StandardCharsets.UTF_8));
        }
        say("zip " + entries);
        say("sha-256 " + hex(MessageDigest.getInstance("SHA-256").digest(data)));
        say("sha3-256 " + hex(MessageDigest.getInstance("SHA3-256").digest("abc".getBytes())));
        say("md5 " + hex(MessageDigest.getInstance("MD5").digest("abc".getBytes())));
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec("key".getBytes(), "HmacSHA256"));
        say("hmac " + hex(mac.doFinal("The quick brown fox jumps over the lazy dog".getBytes())));
        byte[] key = new byte[16], iv = new byte[12];
        for (int i = 0; i < 16; i++)
            key[i] = (byte) i;
        Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
        c.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, iv));
        byte[] sealed = c.doFinal("secret message".getBytes());
        say("aes-gcm " + hex(sealed));
        c.init(Cipher.DECRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, iv));
        say("opened " + new String(c.doFinal(sealed)));
        KeyPairGenerator kpg = KeyPairGenerator.getInstance("EC");
        kpg.initialize(new java.security.spec.ECGenParameterSpec("secp256r1"));
        KeyPair kp = kpg.generateKeyPair();
        Signature sig = Signature.getInstance("SHA256withECDSA");
        sig.initSign(kp.getPrivate());
        sig.update(data);
        byte[] signed = sig.sign();
        sig.initVerify(kp.getPublic());
        sig.update(data);
        boolean ok = sig.verify(signed);
        data[0] ^= 1;
        sig.initVerify(kp.getPublic());
        sig.update(data);
        say("ecdsa verifies " + ok + ", not after a change " + !sig.verify(signed));
        byte[] seed = new byte[32];
        SecureRandom.getInstanceStrong().nextBytes(seed);
        byte[] more = new byte[32];
        new SecureRandom().nextBytes(more);
        say("secure random differs " + !Arrays.equals(seed, more) + " "
            + !Arrays.equals(seed, new byte[32]));
    }

    static void time() {
        LocalDate d = LocalDate.of(2024, 2, 28).plusDays(2);
        say("date " + d + " " + d.getDayOfWeek() + " leap " + d.isLeapYear());
        Instant i = Instant.ofEpochSecond(1_700_000_000L);
        say("instant " + i + " in Warsaw " + i.atZone(ZoneId.of("Europe/Warsaw")));
        say("summer " + LocalDateTime.of(2025, 7, 1, 12, 0).atZone(ZoneId.of("Europe/Warsaw"))
            .withZoneSameInstant(ZoneId.of("America/New_York")));
        say("formatted " + DateTimeFormatter.ofPattern("EEEE d MMMM uuuu", Locale.forLanguageTag("pl"))
            .format(LocalDate.of(2025, 12, 24)));
        say("period " + Period.between(LocalDate.of(1990, 5, 17), LocalDate.of(2025, 3, 1))
            + " duration " + Duration.ofSeconds(100000).plusMillis(1));
        long t0 = System.nanoTime();
        say("clock moves " + (System.nanoTime() >= t0) + " now after 2024 "
            + (System.currentTimeMillis() > 1_704_067_200_000L));
    }

    static void network(String host, int port, int closed) throws IOException {
        try (Socket s = new Socket()) {
            s.connect(new InetSocketAddress(host, port), 30000);
            s.setSoTimeout(30000);
            PrintWriter w = new PrintWriter(new OutputStreamWriter(s.getOutputStream(),
                StandardCharsets.UTF_8), true);
            BufferedReader r = new BufferedReader(new InputStreamReader(s.getInputStream(),
                StandardCharsets.UTF_8));
            w.println("hello over tcp, zażółć");
            say("echo " + r.readLine());
        }
        // A port of its own, as soon as it is bound
        try (ServerSocket ss = new ServerSocket(0)) {
            say("server socket bound to a port of its own " + (ss.getLocalPort() >= 1024));
        }
        try (Socket s = new Socket()) {
            s.connect(new InetSocketAddress(host, closed), 30000);
            say("connected to a closed port");
        } catch (ConnectException e) {
            say("closed port refused");
        }
    }

    public static void main(String[] args) throws Throwable {
        say("Java " + Runtime.version().feature() + " " + System.getProperty("os.arch")
            + " " + System.getProperty("file.encoding") + " "
            + System.getProperty("java.vm.name"));
        numbers();
        text();
        collections();
        language();
        jit();
        memory();
        threads();
        files(Paths.get(args[3]));
        bytes();
        time();
        network(args[0], Integer.parseInt(args[1]), Integer.parseInt(args[2]));
        say("the end");
    }
}

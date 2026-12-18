// A program that fails: t_java checks that the exception's name and
// message, and the file and line of each frame, come out as on Linux,
// and that java ends with code 1.

public class JBad {
    static int weigh(int[] parts) {
        int sum = 0;
        for (int p : parts)
            sum += p;
        if (sum > 10)
            throw new IllegalStateException("too heavy: " + sum);
        return sum;
    }

    public static void main(String[] args) {
        System.out.println("weighing " + weigh(new int[] {1, 2, 3}));
        System.out.println("weighing " + weigh(new int[] {4, 5, 6}));
    }
}

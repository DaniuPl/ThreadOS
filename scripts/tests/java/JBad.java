// t_java: a program that fails - where, and with what
public class JBad {
    static int weigh(int[] items, int n) {
        int sum = 0;
        for (int x : items)
            sum += x;
        return sum / n;
    }

    public static void main(String[] args) {
        System.out.println("weighing");
        System.out.println(weigh(new int[] { 1, 2, 3 }, args.length));
    }
}

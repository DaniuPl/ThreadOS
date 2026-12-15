// t_java: a program in a package, made into a jar and run from it
package hello;

public class Hello {
    public static void main(String[] args) {
        System.out.println("Hello from a jar: " + String.join(" ", args));
    }
}

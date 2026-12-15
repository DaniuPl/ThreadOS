/* Empty on purpose. OpenJDK's configure looks for this header even for
 * a JDK without a screen (--enable-headless-only), and stops when it is
 * not there; nothing that includes it is built for ThreadOS - java.desktop,
 * the module that prints, plays sound and draws, is left out
 * (MODULES_FILTER in the Makefile). */

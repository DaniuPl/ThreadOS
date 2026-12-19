/* JSpecify's @Nullable, as LWJGL's sources name it (apps/lwjgl): the
   annotation is read by tools that check for nulls, never by the VM, so
   this declaration only lets the sources compile; it is not in the jar */
package org.jspecify.annotations;

import java.lang.annotation.*;

@Documented
@Retention(RetentionPolicy.RUNTIME)
@Target(ElementType.TYPE_USE)
public @interface Nullable {}

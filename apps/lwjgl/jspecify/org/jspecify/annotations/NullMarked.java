/* JSpecify's @NullMarked, as LWJGL's sources name it (apps/lwjgl;
   Nullable.java says why it is declared here) */
package org.jspecify.annotations;

import java.lang.annotation.*;

@Documented
@Retention(RetentionPolicy.RUNTIME)
@Target({ElementType.MODULE, ElementType.PACKAGE, ElementType.TYPE,
         ElementType.METHOD, ElementType.CONSTRUCTOR})
public @interface NullMarked {}

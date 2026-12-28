#ifndef THREADOS_EC_H
#define THREADOS_EC_H

/* A laptop's embedded controller (kernel/ec.c), as ACPICA needs it. In
   the order power.c starts them: */

/* The one the table ECDT names, before the devices are initialised */
void ec_early(void);
/* The one that is a device; 1 = there is an embedded controller */
int ec_find(void);
/* Its events, once everybody they may be about can be told */
void ec_listen(void);

/* For the shell's 'acpi' */
void ec_report(void);

#endif

#ifndef THREADOS_USBMOUSE_H
#define THREADOS_USBMOUSE_H

/* A USB mouse in the HID boot protocol. Looks for one on the ports the
   controller layer reports and, having found it, starts a thread that
   feeds its movement into the same pointer the PS/2 driver moves.
   Returns 1 when one was found. */
int usbmouse_init(void);
/* Whether one was found and is being read */
int usbmouse_present(void);

/* The mouse interface of a device somebody else configured - a mouse
   whose first interface is a keyboard's, which the keyboard driver
   sets up: 'iface' switched to the boot protocol and its interrupt IN
   endpoint read from now on, until the port is unplugged. 0 = done. */
int usbmouse_bind(int port, int dev, int iface, int ep, int maxpacket,
                  int interval);

#endif

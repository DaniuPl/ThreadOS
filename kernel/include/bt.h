#ifndef THREADOS_BT_H
#define THREADOS_BT_H

#include <stdint.h>

/* Bluetooth: the HCI conversation with an adapter
 *
 * Every Bluetooth adapter, whatever is inside it, answers the same
 * language: HCI. Commands go down, events come back, and the packets
 * have the same shape whether the adapter sits on USB, on a serial
 * port or on SDIO. In a laptop it sits on USB - internally, on the
 * same bus as the webcam - so this driver speaks to it through the USB
 * layer we already have: commands as control transfers, events on an
 * interrupt endpoint.
 *
 * HCI commands and events plus the ACL bulk framing, pairing (classic
 * Secure Simple Pairing, LE legacy pairing), keyboards and mice over
 * LE (HID over GATT, kernel/gatt.c) and headphones over classic
 * Bluetooth (A2DP, kernel/a2dp.c) are here. QEMU has no Bluetooth
 * device, so t_bt checks recorded packets and, against an adapter it
 * makes up (scripts/btadapter.py), the conversation that finds devices.
 */

/* Looks for an adapter on the USB bus and wakes it: reset, address,
   name, version. 1 = there is one. */
int bt_init(void);

int bt_present(void);
int bt_acl_available(void);

/* HCI ACL data on the adapter's bulk endpoints. Receive waits for one
   USB transfer and returns the L2CAP payload length, or -1. */
int bt_acl_send(uint16_t handle, uint8_t packet_boundary, uint8_t broadcast,
                const void *payload, uint16_t len);
int bt_acl_receive(uint16_t *handle, uint8_t *packet_boundary,
                   uint8_t *broadcast, void *payload, uint16_t capacity);

/* When there is none: why - a sentence for a person. */
const char *bt_why(void);

/* The adapter's own address and what it says about itself */
const char *bt_address(void);
const char *bt_name(void);
const char *bt_version(void);

/* A search for devices in range: an inquiry for classic ones (phones,
   headsets, computers), with their names, and an active LE scan at the
   same time. Returns how many were heard, or -1 when there is no
   adapter. */
int bt_scan(uint32_t seconds);

/* The same search in a thread of its own, for whoever cannot wait for
   it - a program asking through a system call. 0 = it started; -1 =
   no adapter, or a search is running already. */
int bt_scan_start(void);
int bt_scanning(void);

/* Everything above, in one structure for a program (bt_info.h) */
struct bt_info;
void bt_info_fill(struct bt_info *out);

int bt_found(void);
const char *bt_found_addr(int i);
const char *bt_found_name(int i);
int bt_found_rssi(int i);
/* What a device with no name says it is ("Apple headphones"), in
   English; "" when it says nothing */
const char *bt_found_kind(int i);
/* The same in the system's language, into out: its length, 0 for none */
int bt_found_kind_text(int i, char *out, int room);

/* Feeds one event packet through the parser - the transport's job in
   normal life, and a test's job when there is no adapter. */
void bt_event(const uint8_t *pkt, int len);

/* Runs the recorded packets through the parser and prints what it
   understood. This is the only part of Bluetooth that can be tested
   without an adapter, and it says so. */
void bt_selftest(void);

/* Pairing a classic device (Secure Simple Pairing), by its address
   ("aa:bb:..") or its place in the last search ("1".."9"): started on a
   thread of its own; 0 = started, -1 = no adapter, busy, or not a
   classic device. The state goes CONNECTING, CONFIRM (the number both
   devices show, to be answered with bt_pair_answer), BONDING, then
   PAIRED or FAILED (bt_pair_why). A device paired before answers with
   the key kept, and nothing is asked. */
#define BT_PAIR_IDLE       0
#define BT_PAIR_CONNECTING 1
#define BT_PAIR_CONFIRM    2
#define BT_PAIR_BONDING    3
#define BT_PAIR_PAIRED     4
#define BT_PAIR_FAILED     5
int bt_pair_start(const char *addr_or_index);
void bt_pair_answer(int yes);
int bt_pair_state(void);
uint32_t bt_pair_number(void);
const char *bt_pair_name(void);
const char *bt_pair_why(void);
int bt_paired(const char *addr);
int bt_forget(const char *addr);
int bt_paired_list(char names[][32], char addrs[][18], int max);

/* A paired LE keyboard or mouse is kept connected while it is in reach,
   and connected again when it comes back. What it is connected as right
   now: BT_LINK_KEYS | BT_LINK_POINTER, or 0 when it is not. */
#define BT_LINK_KEYS    1
#define BT_LINK_POINTER 2
#define BT_LINK_SOUND   4               /* headphones, playing what we play */
int bt_connected(const char *addr);

/* Paired headphones (A2DP) are connected the same way, over classic
   Bluetooth. While they are, the sound calls play through them
   (kernel/sound.c): put takes 16-bit stereo at 48 kHz and says how
   many frames it took (0 when full, -1 when they went away). */
int bt_audio_ready(void);
const char *bt_audio_name(void);
const char *bt_audio_text(void);        /* the codec's settings, in words */
int bt_audio_put(const int16_t *pcm, uint32_t frames);
uint32_t bt_audio_queued(void);
void bt_audio_drop(void);

#endif

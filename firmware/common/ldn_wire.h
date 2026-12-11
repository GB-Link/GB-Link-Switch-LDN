#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void ldn_wire_enable(void);
bool ldn_wire_active(void);
/* No part of a frame from the host is waiting for the rest. */
bool ldn_wire_between_frames(void);
void ldn_wire_session(uint32_t session);
void ldn_wire_feed(uint8_t byte, void (*dispatch)(const char *));
/* Frames from the host that arrived damaged and were dropped. */
uint32_t ldn_wire_bad_frames(void);

/* Binary RFU1 adapter frames, framed like UDP datagrams (kinds 4/5).
   Kind 6 to the host, kind 7 from it. */
void ldn_wire_send_rfu(const uint8_t *frame, size_t length);
void ldn_wire_set_rfu_handler(void (*handler)(const uint8_t *frame, size_t length));
int ldn_wire_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* 3DS mode: the Game Boy wrapper's host messages, `type | seq | payload` as uds_wire.h numbers them. Kind 8 from the host (no
   session check, not acknowledged), kind 9 to it (request id 0; any task). */
void ldn_wire_set_vc_handler(void (*handler)(const uint8_t *message, size_t length));
void ldn_wire_send_vc(const uint8_t *message, size_t length);
/* Appended to LDN_HELLO's capability list, with its leading comma (",vc-host"). */
void ldn_wire_set_capabilities(const char *more);

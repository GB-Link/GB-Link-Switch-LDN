#pragma once
#include <stddef.h>
#include "ldn_keys.h"

/* Standalone bridge: finds the Switch's room, joins it, and relays between the
   GB-Link adapter and the Pia session entirely on-device. */

/* The bridge's state needs this much memory from the board's start-up (CONFIG_BRIDGE_STATE_IN_3DS_BLOCK), 0 when it is static. */
size_t pia_bridge_state_size(void);
/* The memory for it (NULL: from the heap), before anything else of the bridge runs. */
void pia_bridge_set_state(void *memory);

void pia_bridge_start(void);
void pia_bridge_stop(void);
bool pia_bridge_running(void);
/* Joined to a room and relaying. */
bool pia_bridge_in_session(void);
void pia_bridge_poll(void);
void pia_bridge_room(const ldn_network_t *net);
void pia_bridge_status(char *out, size_t cap);

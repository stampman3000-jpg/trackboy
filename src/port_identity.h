#ifndef TRACKERBOY_PORT_IDENTITY_H
#define TRACKERBOY_PORT_IDENTITY_H
#include <stdint.h>
#include <stdio.h>
/* Choose an unused nonzero instance ID, ignoring the caller's ALSA client.
 * Names are TrackerBoy followed by exactly eight hexadecimal digits. */
uint32_t tb_port_identity(FILE *clients, uint32_t preferred, int own_client);
#endif

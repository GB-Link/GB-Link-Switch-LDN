/* AES-CCM on the chip's AES hardware for gbwrap/uds-ccmp.c (udsCcmSetBackend), in place of its AES in C. */
#ifndef CCM_HW_H
#define CCM_HW_H

#include <stdbool.h>

/* Checks the hardware's AES-CCM against uds-ccmp.c's own on a set of frames and, when every one matches, has uds-ccmp.c use it.
 * Logs the verdict and both times for a typical frame. Call once, before anything encrypts. */
bool ccm_hw_install(void);

#endif

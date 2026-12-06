// SPDX-License-Identifier: MIT
#ifndef CAPTIVE_CLIENT_IDENTITY_H
#define CAPTIVE_CLIENT_IDENTITY_H

#include <stddef.h>

/**
 * @brief Classify a client using an unverified browser user-agent hint.
 * @param[in] ua User-agent string, or NULL if unavailable.
 * @return Static platform label, or an empty string if unrecognized.
 */
const char *captive_client_type(const char *ua);

/**
 * @brief Copy a bounded client name, replacing non-printable bytes for the OLED.
 * @param[out] out Destination buffer when capacity is nonzero.
 * @param[in] capacity Destination size, including the terminator.
 * @param[in] name Source bytes.
 * @param[in] length Maximum source bytes to examine.
 */
void captive_client_copy_name(char *out, size_t capacity,
                              const char *name, size_t length);

#endif

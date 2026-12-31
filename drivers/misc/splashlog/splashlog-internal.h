/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SPLASHLOG_INTERNAL_H
#define __SPLASHLOG_INTERNAL_H

#include <linux/types.h>

bool splashlog_input_should_register(void);
void splashlog_input_report(unsigned int code, int value);
int splashlog_input_handle_count(void);
void splashlog_input_device_ready(void);
const char *splashlog_input_state_name(void);
bool splashlog_input_menu_open(void);
void splashlog_input_short_press(void);
void splashlog_input_reverse_press(void);
void splashlog_input_confirm(void);
void splashlog_input_open_menu(void);

#endif

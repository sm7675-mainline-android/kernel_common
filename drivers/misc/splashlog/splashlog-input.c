// SPDX-License-Identifier: GPL-2.0-only

#include <linux/atomic.h>
#include <linux/input.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/slab.h>

#include "splashlog-internal.h"

#define SPLASHLOG_KEY_STATE_VOLUMEUP	BIT(0)
#define SPLASHLOG_KEY_STATE_VOLUMEDOWN	BIT(1)

#define SPLASHLOG_HOLD_CONFIRM_MS	1000
#define SPLASHLOG_HOLD_MENU_MS	3000

static atomic_t sl_key_handles = ATOMIC_INIT(0);
static atomic_t sl_key_state = ATOMIC_INIT(0);
static atomic_t sl_down_pressed = ATOMIC_INIT(0);
static atomic_t sl_down_hold_stage = ATOMIC_INIT(0);
static struct delayed_work sl_down_hold_work;
static struct work_struct sl_down_release_work;

void splashlog_input_report(unsigned int code, int value)
{
	int key_state;

	if (value != 0 && value != 1)
		return;

	if (code == KEY_VOLUMEUP) {
		key_state = SPLASHLOG_KEY_STATE_VOLUMEUP;
	} else if (code == KEY_VOLUMEDOWN) {
		key_state = SPLASHLOG_KEY_STATE_VOLUMEDOWN;
	} else {
		return;
	}

	if (value)
		atomic_or(key_state, &sl_key_state);
	else
		atomic_andnot(key_state, &sl_key_state);
}

int splashlog_input_handle_count(void)
{
	return atomic_read(&sl_key_handles);
}

const char *splashlog_input_state_name(void)
{
	switch (atomic_read(&sl_key_state)) {
	case 0:
		return "NONE";
	case SPLASHLOG_KEY_STATE_VOLUMEUP:
		return "VOL+";
	case SPLASHLOG_KEY_STATE_VOLUMEDOWN:
		return "VOL-";
	default:
		return "MULTI";
	}
}

static void sl_down_release_workfn(struct work_struct *work)
{
	if (atomic_read(&sl_down_hold_stage) == 0)
		splashlog_input_short_press();
}

static void sl_down_hold_workfn(struct work_struct *work)
{
	int stage;

	if (!atomic_read(&sl_down_pressed))
		return;

	stage = atomic_read(&sl_down_hold_stage);
	if (stage == 0) {
		if (splashlog_input_menu_open()) {
			atomic_set(&sl_down_hold_stage, 1);
			splashlog_input_confirm();
			return;
		}

		splashlog_input_reverse_press();
		mod_delayed_work(system_wq, &sl_down_hold_work,
				msecs_to_jiffies(SPLASHLOG_HOLD_MENU_MS -
						 SPLASHLOG_HOLD_CONFIRM_MS));
		atomic_set(&sl_down_hold_stage, 2);
		return;
	}

	if (stage == 2 && !splashlog_input_menu_open()) {
		atomic_set(&sl_down_hold_stage, 3);
		splashlog_input_open_menu();
	}
}

static void sl_down_control_event(int value)
{
	if (value == 1) {
		if (atomic_xchg(&sl_down_pressed, 1))
			return;
		atomic_set(&sl_down_hold_stage, 0);
		mod_delayed_work(system_wq, &sl_down_hold_work,
				msecs_to_jiffies(SPLASHLOG_HOLD_CONFIRM_MS));
	} else if (value == 0) {
		if (!atomic_xchg(&sl_down_pressed, 0))
			return;
		cancel_delayed_work(&sl_down_hold_work);
		schedule_work(&sl_down_release_work);
	}
}

static void sl_input_event(struct input_handle *handle, unsigned int type,
			   unsigned int code, int value)
{
	if (type == EV_KEY)
		if (code == KEY_VOLUMEDOWN)
			sl_down_control_event(value);
	if (type == EV_KEY)
		splashlog_input_report(code, value);
}

static int sl_input_connect(struct input_handler *handler,
			    struct input_dev *dev,
			    const struct input_device_id *id)
{
	struct input_handle *handle;
	int ret;
	if (!test_bit(KEY_VOLUMEUP, dev->keybit) &&
	    !test_bit(KEY_VOLUMEDOWN, dev->keybit))
		return -ENODEV;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "splashlog";
	ret = input_register_handle(handle);
	if (ret)
		goto err_free;

	ret = input_open_device(handle);
	if (ret)
		goto err_unregister;

	atomic_inc(&sl_key_handles);
	splashlog_input_device_ready();
	return 0;

err_unregister:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return ret;
}

static void sl_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	atomic_dec(&sl_key_handles);
	kfree(handle);
}

static const struct input_device_id sl_input_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT,
		.evbit = { BIT_MASK(EV_KEY) },
	},
	{ },
};

static struct input_handler sl_input_handler = {
	.event = sl_input_event,
	.connect = sl_input_connect,
	.disconnect = sl_input_disconnect,
	.name = "splashlog",
	.id_table = sl_input_ids,
};

static int __init sl_input_init(void)
{
	int ret;

	if (!splashlog_input_should_register())
		return 0;

	INIT_DELAYED_WORK(&sl_down_hold_work, sl_down_hold_workfn);
	INIT_WORK(&sl_down_release_work, sl_down_release_workfn);
	ret = input_register_handler(&sl_input_handler);
	if (ret)
		pr_err("splashlog: input handler registration failed: %d\n", ret);
	else
		pr_info("splashlog: volume-key controls registered\n");

	return ret;
}
late_initcall(sl_input_init);
